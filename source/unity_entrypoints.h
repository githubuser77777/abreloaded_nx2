/* unity_entrypoints.h -- UnityPlayer native methods recovered from the Angry
 * Birds Reloaded libunity.so binaries, arm64 / IL2CPP.
 *
 * Regenerate an entrypoint table with:
 *   python3 tools/extract_entrypoints.py libunity.so
 *
 * Offsets are link-time addresses for one exact libunity.so and are selected
 * by ABR_TARGET_V4_8_27809. They are not portable across game or Unity builds:
 * a stale offset calls into an unrelated function. JNI_OnLoad comes from the
 * exported symbol table; drive entrypoints come from Unity's relocated
 * JNINativeMethod tables. The v4.8.27809 table also changes initJni's signature,
 * so its extra integer argument is supplied by the caller.
 *
 * Runtime address = unity_mod.load_virtbase + offset (the .so links at base 0).
 */
#ifndef UNITY_ENTRYPOINTS_H
#define UNITY_ENTRYPOINTS_H

#include <stdint.h>
#include "so_util.h"

/* ---- UnityPlayer native method offsets (link-time vaddr) ---------------- */
#if ABR_TARGET_V4_8_27809
/* v4.8.27809, Unity 6000.0.77f1; recovered from its JNINativeMethod table
 * and exported JNI_OnLoad symbol in libunity.so. */
#define OFF_JNI_OnLoad                    0xa7103c
#define OFF_initJni                       0xa6fe8c
#define OFF_nativeRecreateGfxState        0xa70158
#define OFF_nativeSendSurfaceChangedEvent 0xa701c0
#define OFF_nativeRender                  0xa7042c
#define OFF_nativeInjectEvent             0xa7048c
#define OFF_nativeResume                  0xa70044
#define OFF_nativeFocusChanged            0xa700f4
#define OFF_nativeDone                    0xa6ff00
#define OFF_nativeApplicationUnload       0xa700a4
#else
/* v2.2.16218, Unity 2022.3.7f1. */
/* JNI_OnLoad */
#define OFF_JNI_OnLoad                    0x9ca390 /* (JavaVM*,reserved)->jint  caches VM, registers natives */
/* drive-critical */
#define OFF_initJni                       0x9c956c /* (env,thiz,Context)                  */
#define OFF_nativeRecreateGfxState        0x9c97bc /* (env,thiz,int,Surface)  set surface */
#define OFF_nativeSendSurfaceChangedEvent 0x9c9824 /* (env,thiz)                          */
#define OFF_nativeRender                  0x9c987c /* (env,thiz)->Z   per-frame; false=stop */
#define OFF_nativeInjectEvent             0x9c98dc /* (env,thiz,InputEvent,int)->Z input  */
#define OFF_nativePause                   0x9c9608 /* (env,thiz)->Z                       */
#define OFF_nativeResume                  0x9c966c /* (env,thiz)                          */
#define OFF_nativeFocusChanged            0x9c974c /* (env,thiz,Z)                        */
#define OFF_nativeDone                    0x9c9578 /* (env,thiz)->Z   shutdown            */
#define OFF_nativeApplicationUnload       0x9c96fc /* (env,thiz)                          */
#define OFF_nativeLowMemory               0x9c96b4 /* (env,thiz)                          */
#define OFF_nativeOrientationChanged      0x9ca2d8 /* (env,thiz,int,int)                  */
/* secondary / usually unused for a port */
#define OFF_nativeUnitySendMessage        0x9c9eec /* (env,thiz,String,String,byte[])     */
#define OFF_nativeMuteMasterAudio         0x9ca0fc /* (env,thiz,Z)                        */
#define OFF_nativeGetNoWindowMode         0x9ca338 /* (env,thiz)->Z                       */
#define OFF_nativeIsAutorotationOn        0x9ca09c /* (env,thiz)->Z                       */
#define OFF_nativeSetLaunchURL            0x9ca1a0 /* (env,thiz,String)                   */
#define OFF_nativeRestartActivityIndicator 0x9ca158 /* (env,thiz)   -- present in this build */
/* soft keyboard (route via SoftInputProvider stub; not needed for first boot) */
#define OFF_nativeSetInputArea            0x9c9bd4
#define OFF_nativeSetKeyboardIsVisible    0x9c9c54
#define OFF_nativeSetInputString          0x9c9cac
#define OFF_nativeSetInputSelection       0x9c9d4c
#define OFF_nativeSoftInputClosed         0x9c9e9c
#define OFF_nativeSoftInputCanceled       0x9c9db4
#define OFF_nativeSoftInputLostFocus      0x9c9e04
#define OFF_nativeReportKeyboardConfigChanged 0x9c9e54
/* This engine has nativeSendSurfaceChangedEvent but not the later
 * nativeSendSurfaceChanged. The core only ever calls the *Event form; the
 * alias keeps any stray reference compiling. */
#define OFF_nativeSendSurfaceChanged      OFF_nativeSendSurfaceChangedEvent

/* nativeHidePreservedContent is not in this build's table either (the scan
 * finds 26 natives and it is not among them). The loader core
 * declares it but never calls it. Resolving it to 0 makes an accidental call
 * fail loudly instead of jumping into the middle of an unrelated function. */
#define OFF_nativeHidePreservedContent    0x0      /* ABSENT in 2022.3.7f1 -- do not call */
#define ABR_HAVE_HIDE_PRESERVED_CONTENT    0
#endif

/* ---- JNI native signatures: ret (*)(JNIEnv*, jobject thiz, args...) ----- */
typedef void     (*fn_initJni)(void*,void*,void*,int32_t);
typedef void     (*fn_gfxstate)(void*,void*,int32_t,void*);
typedef void     (*fn_v)(void*,void*);
typedef uint8_t  (*fn_z)(void*,void*);
typedef void     (*fn_vz)(void*,void*,int32_t);
typedef uint8_t  (*fn_inject)(void*,void*,void*,int32_t);
typedef void     (*fn_orient)(void*,void*,int32_t,int32_t);

#define UNITY_RESOLVE(mod, off) ((void*)((uintptr_t)(mod).load_virtbase + (off)))

/* ===========================================================================
 * Drive sequence (what the Java UnityPlayer does; you do it in main.c):
 *
 *   initJni(env, thiz, fake_context);                  // early init
 *   nativeRecreateGfxState(env, thiz, 0, fake_surface);// give it the surface
 *   nativeSendSurfaceChangedEvent(env, thiz);          // engine builds GL state
 *   for (;;) {
 *       // input: nativeInjectEvent(env,thiz, motionEvent, deviceId);
 *       if (!nativeRender(env, thiz)) break;           // false == engine wants out
 *   }
 *   nativeApplicationUnload(env, thiz);  nativeDone(env, thiz);
 *
 * NOTE on input: nativeInjectEvent takes a Java InputEvent/MotionEvent jobject,
 * which the engine then queries back via JNI (getActionMasked/getX/getY/
 * getPointerId/getPointerCount...). Fruit Ninja is a swipe game driven ENTIRELY
 * by this path -- it is the single most load-bearing subsystem in the port.
 * Sub-frame swipe sampling matters here in a way it did not for PvZ: the blade
 * trail is built from the MotionEvent history, so feeding one point per frame
 * gives coarse, "steppy" slices. See PORTING_FRUITNINJA.md sec 8.
 * =========================================================================== */

/* ---- Non-UnityPlayer native tables also present in this build (FYI) -------
 * We do NOT register/drive these; listed only so nobody re-hunts them.
 *   choreographer   nOnChoreographer                     @0xb458ec
 *   swappy          nOnRefreshPeriodChanged              @0xb47bec
 *                   nSetSupportedRefreshPeriods          @0xb47a0c
 *   ARCore          initializeARCore/pause/resume        @0x5e34e4/0x5e3548/0x5e359c
 *   Camera2         initCamera2Jni/deinit                @0x6035fc/0x603648
 *                   nativeFrameReady/SurfaceTextureReady @0x607b38/0x6079d0
 *   HFP audio       initHFPStatusJni/deinit              @0x5e61b0/0x5e61fc
 *   audio volume    onAudioVolumeChanged                 @0x5ec484
 *   query status    nativeStatusQueryResult              @0x5e53dc
 *   orient lock     nativeUpdateOrientationLockState     @0x5ec5c0
 *
 * (This build does NOT register nativeGetSoftInputType, which the 2022.3.62
 *  builds do. Nothing in the loader calls it.)
 * -------------------------------------------------------------------------- */

#endif /* UNITY_ENTRYPOINTS_H */
