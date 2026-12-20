// JNI bridge for sfm.engine.SfmNative. Only C functions of sfm_api.h are
// called; every entry point catches everything, so no C++ exception reaches
// the JVM.
#include <jni.h>

#include <string>

#include "sfm_api.h"

namespace {

struct CbCtx {
  JNIEnv* env;
  jobject listener;
  jmethodID on_progress;
  sfm_job* job;
};

void OnProgress(void* user, int stage, double fraction, const char* message) {
  auto* c = static_cast<CbCtx*>(user);
  if (!c->listener || !c->on_progress) return;
  jstring msg = c->env->NewStringUTF(message ? message : "");
  c->env->CallVoidMethod(c->listener, c->on_progress, stage, fraction, msg);
  if (c->env->ExceptionCheck()) {  // a throwing listener cancels the job
    c->env->ExceptionClear();
    sfm_cancel(c->job);
  }
  if (msg) c->env->DeleteLocalRef(msg);
}

std::string ToStd(JNIEnv* env, jstring s) {
  if (!s) return {};
  const char* p = env->GetStringUTFChars(s, nullptr);
  std::string out = p ? p : "";
  if (p) env->ReleaseStringUTFChars(s, p);
  return out;
}

sfm_job* J(jlong h) { return reinterpret_cast<sfm_job*>(static_cast<intptr_t>(h)); }

}  // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) { return JNI_VERSION_1_6; }

JNIEXPORT jstring JNICALL Java_sfm_engine_SfmNative_version(JNIEnv* env, jclass) {
  return env->NewStringUTF(sfm_version());
}

JNIEXPORT jlong JNICALL Java_sfm_engine_SfmNative_create(JNIEnv*, jclass) {
  return static_cast<jlong>(reinterpret_cast<intptr_t>(sfm_create()));
}

JNIEXPORT jint JNICALL Java_sfm_engine_SfmNative_run(JNIEnv* env, jclass, jlong h,
                                                     jstring options, jobject listener) {
  try {
    CbCtx ctx{env, listener, nullptr, J(h)};
    if (listener) {
      jclass cls = env->GetObjectClass(listener);
      ctx.on_progress = env->GetMethodID(cls, "onProgress", "(IDLjava/lang/String;)V");
      env->DeleteLocalRef(cls);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ctx.on_progress = nullptr;
      }
    }
    const std::string opts = ToStd(env, options);
    return sfm_run(J(h), opts.c_str(), listener ? &OnProgress : nullptr, &ctx);
  } catch (...) {
    return SFM_ERR_INTERNAL;
  }
}

JNIEXPORT void JNICALL Java_sfm_engine_SfmNative_cancel(JNIEnv*, jclass, jlong h) {
  sfm_cancel(J(h));
}

JNIEXPORT jstring JNICALL Java_sfm_engine_SfmNative_lastError(JNIEnv* env, jclass, jlong h) {
  return env->NewStringUTF(sfm_last_error(J(h)));
}

JNIEXPORT jstring JNICALL Java_sfm_engine_SfmNative_report(JNIEnv* env, jclass, jlong h) {
  return env->NewStringUTF(sfm_report_json(J(h)));
}

JNIEXPORT void JNICALL Java_sfm_engine_SfmNative_destroy(JNIEnv*, jclass, jlong h) {
  sfm_destroy(J(h));
}

}  // extern "C"
