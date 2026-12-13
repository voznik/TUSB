#include "OboeAudioDriver.h"

#include <jni.h>
#include <mutex>
#include <string>

namespace {

JavaVM* gJvm = nullptr;

struct DriverHandle {
    tusb_looper::OboeAudioDriver driver;
    std::mutex listenerMutex;
    jobject listenerGlobalRef = nullptr;
    jmethodID onDisconnectedMethod = nullptr;
};

DriverHandle* fromHandle(jlong handle) {
    return reinterpret_cast<DriverHandle*>(handle);
}

void clearListenerLocked(JNIEnv* env, DriverHandle* holder) {
    if (holder->listenerGlobalRef != nullptr) {
        env->DeleteGlobalRef(holder->listenerGlobalRef);
        holder->listenerGlobalRef = nullptr;
    }
    holder->onDisconnectedMethod = nullptr;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
    gJvm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT jlong JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeCreate(JNIEnv* /*env*/, jclass /*clazz*/) {
    auto* holder = new DriverHandle();
    return reinterpret_cast<jlong>(holder);
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeDestroy(JNIEnv* env,
                                                                 jclass /*clazz*/,
                                                                 jlong handle) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }

    holder->driver.setDisconnectListener(nullptr);
    holder->driver.stop();

    {
        std::lock_guard<std::mutex> lock(holder->listenerMutex);
        clearListenerLocked(env, holder);
    }

    delete holder;
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativePrepare(JNIEnv* /*env*/,
                                                                 jclass /*clazz*/,
                                                                 jlong handle,
                                                                 jdouble sampleRate,
                                                                 jint maxBlockSize,
                                                                 jint maxLayers,
                                                                 jfloat maxLoopSeconds) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }
    holder->driver.prepare(sampleRate, maxBlockSize, maxLayers, maxLoopSeconds);
}

JNIEXPORT jint JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeStartAudio(JNIEnv* /*env*/,
                                                                    jclass /*clazz*/,
                                                                    jlong handle,
                                                                    jint routingMode,
                                                                    jint inputDeviceId,
                                                                    jint outputDeviceId,
                                                                    jboolean useI16Fallback) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return -1;
    }
    const auto mode = (routingMode == static_cast<jint>(tusb_looper::RoutingMode::ModeB))
        ? tusb_looper::RoutingMode::ModeB
        : tusb_looper::RoutingMode::ModeA;

    return holder->driver.start(mode,
                                inputDeviceId,
                                outputDeviceId,
                                useI16Fallback == JNI_TRUE);
}

JNIEXPORT jint JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeStartAudioUsbfsCapture(
    JNIEnv* /*env*/,
    jclass /*clazz*/,
    jlong handle,
    jint usbfsFd,
    jint endpointAddress,
    jint maxPacketSize,
    jint subslotSize,
    jint bitResolution,
    jint channels,
    jint outputDeviceId,
    jboolean useI16Fallback) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return -1;
    }
    return holder->driver.startModeBWithUsbfsCapture(usbfsFd,
                                                     endpointAddress,
                                                     maxPacketSize,
                                                     subslotSize,
                                                     bitResolution,
                                                     channels,
                                                     outputDeviceId,
                                                     useI16Fallback == JNI_TRUE);
}

JNIEXPORT jint JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeStartAudioUsbfsDuplex(
    JNIEnv* /*env*/,
    jclass /*clazz*/,
    jlong handle,
    jint usbfsFd,
    jint inEp,
    jint inMaxPkt,
    jint inSubslot,
    jint inBits,
    jint inCh,
    jint outEp,
    jint outMaxPkt,
    jint outSubslot,
    jint outBits,
    jint outCh) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return -1;
    }
    return holder->driver.startModeAWithUsbfsDuplex(usbfsFd,
                                                    inEp,
                                                    inMaxPkt,
                                                    inSubslot,
                                                    inBits,
                                                    inCh,
                                                    outEp,
                                                    outMaxPkt,
                                                    outSubslot,
                                                    outBits,
                                                    outCh);
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeStopAudio(JNIEnv* /*env*/,
                                                                   jclass /*clazz*/,
                                                                   jlong handle) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }
    holder->driver.stop();
}

JNIEXPORT jboolean JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeSendCommand(JNIEnv* /*env*/,
                                                                     jclass /*clazz*/,
                                                                     jlong handle,
                                                                     jint commandType,
                                                                     jint intArg,
                                                                     jfloat floatArg) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return JNI_FALSE;
    }
    if (commandType < 0 ||
        commandType > static_cast<jint>(looper_core::CommandType::SetInputGain)) {
        return JNI_FALSE;
    }

    const auto cmdType = static_cast<looper_core::CommandType>(commandType);
    return holder->driver.sendCommand(cmdType, intArg, floatArg) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativePollTelemetry(JNIEnv* env,
                                                                       jclass /*clazz*/,
                                                                       jlong handle,
                                                                       jintArray outInts,
                                                                       jfloatArray outFloats) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }

    const looper_core::TelemetrySnapshot snap = holder->driver.getTelemetry();

    if (outInts != nullptr && env->GetArrayLength(outInts) >= 11) {
        jint ints[11] = {
            static_cast<jint>(snap.state),
            static_cast<jint>(snap.mode),
            static_cast<jint>(snap.loopLengthSamples),
            static_cast<jint>(snap.playheadSample),
            static_cast<jint>(snap.activeLayerCount),
            static_cast<jint>(snap.recordedLayerCount),
            static_cast<jint>(snap.maxLayers),
            static_cast<jint>(snap.currentBeat),
            static_cast<jint>(snap.beatsPerBar),
            snap.metronomeEnabled ? 1 : 0,
            snap.inputMonitorEnabled ? 1 : 0
        };
        env->SetIntArrayRegion(outInts, 0, 11, ints);
    }

    if (outFloats != nullptr && env->GetArrayLength(outFloats) >= 5) {
        jfloat floats[5] = {
            snap.inputPeakL,
            snap.inputPeakR,
            snap.outputPeakL,
            snap.outputPeakR,
            snap.bpm
        };
        env->SetFloatArrayRegion(outFloats, 0, 5, floats);
    }
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativePollDiagnostics(JNIEnv* env,
                                                                         jclass /*clazz*/,
                                                                         jlong handle,
                                                                         jlongArray outLongs,
                                                                         jfloatArray outFloats) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }

    const tusb_looper::AudioDiagnostics diag = holder->driver.getDiagnostics();

    if (outLongs != nullptr) {
        const jsize len = env->GetArrayLength(outLongs);
        if (len >= 12) {
            jlong longs[16] = {
                static_cast<jlong>(diag.outputXRuns),
                static_cast<jlong>(diag.inputXRuns),
                static_cast<jlong>(diag.driftUnderruns),
                static_cast<jlong>(diag.driftOverruns),
                static_cast<jlong>(diag.framesPerBurst),
                static_cast<jlong>(diag.sampleRate),
                diag.isI16Output ? 1 : 0,
                diag.isRunning ? 1 : 0,
                diag.isDisconnected ? 1 : 0,
                static_cast<jlong>(diag.lastErrorCode),
                static_cast<jlong>(diag.actualInputDeviceId),
                static_cast<jlong>(diag.actualOutputDeviceId),
                static_cast<jlong>(diag.usbfsFramesCaptured),
                static_cast<jlong>(diag.usbfsPacketsError),
                static_cast<jlong>(diag.usbfsLastErrno),
                static_cast<jlong>(diag.usbfsFramesPlayed)
            };
            const jsize count = (len >= 16) ? 16 : ((len >= 15) ? 15 : 12);
            env->SetLongArrayRegion(outLongs, 0, count, longs);
        }
    }

    if (outFloats != nullptr && env->GetArrayLength(outFloats) >= 2) {
        jfloat floats[2] = {
            diag.estimatedLatencyMs,
            diag.driftRatio
        };
        env->SetFloatArrayRegion(outFloats, 0, 2, floats);
    }
}

JNIEXPORT jstring JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeExportWav(JNIEnv* env,
                                                                   jclass /*clazz*/,
                                                                   jlong handle,
                                                                   jstring filePath) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr || filePath == nullptr) {
        return env->NewStringUTF("Invalid looper handle or file path");
    }

    const char* pathChars = env->GetStringUTFChars(filePath, nullptr);
    if (pathChars == nullptr) {
        return env->NewStringUTF("Failed to read file path string");
    }
    std::string path(pathChars);
    env->ReleaseStringUTFChars(filePath, pathChars);

    std::string errorMsg;
    if (holder->driver.exportWav(path, &errorMsg)) {
        return nullptr;
    }
    if (errorMsg.empty()) {
        errorMsg = "WAV export failed";
    }
    return env->NewStringUTF(errorMsg.c_str());
}

JNIEXPORT void JNICALL
Java_com_opentonex_looper_audio_NativeLooperBridge_nativeSetDisconnectListener(JNIEnv* env,
                                                                               jclass /*clazz*/,
                                                                               jlong handle,
                                                                               jobject listener) {
    auto* holder = fromHandle(handle);
    if (holder == nullptr) {
        return;
    }

    if (gJvm == nullptr) {
        env->GetJavaVM(&gJvm);
    }

    {
        std::lock_guard<std::mutex> lock(holder->listenerMutex);
        clearListenerLocked(env, holder);

        if (listener != nullptr) {
            jclass cls = env->GetObjectClass(listener);
            if (cls != nullptr) {
                jmethodID mid = env->GetMethodID(cls, "onAudioDisconnected", "(I)V");
                env->DeleteLocalRef(cls);
                if (mid != nullptr) {
                    holder->listenerGlobalRef = env->NewGlobalRef(listener);
                    holder->onDisconnectedMethod = mid;
                }
            }
        }
    }

    if (listener == nullptr) {
        holder->driver.setDisconnectListener(nullptr);
        return;
    }

    holder->driver.setDisconnectListener([holder](int32_t errorCode) {
        if (gJvm == nullptr) {
            return;
        }

        JNIEnv* threadEnv = nullptr;
        bool attached = false;
        const jint envStat = gJvm->GetEnv(reinterpret_cast<void**>(&threadEnv), JNI_VERSION_1_6);
        if (envStat == JNI_EDETACHED) {
            if (gJvm->AttachCurrentThread(&threadEnv, nullptr) != JNI_OK || threadEnv == nullptr) {
                return;
            }
            attached = true;
        } else if (envStat != JNI_OK || threadEnv == nullptr) {
            return;
        }

        {
            std::lock_guard<std::mutex> lock(holder->listenerMutex);
            if (holder->listenerGlobalRef != nullptr && holder->onDisconnectedMethod != nullptr) {
                threadEnv->CallVoidMethod(holder->listenerGlobalRef,
                                          holder->onDisconnectedMethod,
                                          static_cast<jint>(errorCode));
                if (threadEnv->ExceptionCheck()) {
                    threadEnv->ExceptionClear();
                }
            }
        }

        if (attached) {
            gJvm->DetachCurrentThread();
        }
    });
}

} // extern "C"
