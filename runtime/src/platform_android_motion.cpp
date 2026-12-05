#include <android/log.h>
#include <android/sensor.h>
#include <android_native_app_glue.h>
#include <jni.h>

#include <cstdlib>
#include <cstring>

#include "platform.h"
#include "platform_android.h"
#include "sixaxis_motion.h"

namespace nx::plat {

namespace {

constexpr int kMotionLooperId = LOOPER_ID_USER;
constexpr int64_t kRotationCacheNs = 250'000'000;
constexpr int32_t kSensorRateUs = 10'000;

ASensorManager* g_sensor_manager = nullptr;
ASensorEventQueue* g_sensor_queue = nullptr;
const ASensor* g_gyro_sensor = nullptr;
const ASensor* g_accel_sensor = nullptr;
android_app* g_motion_app = nullptr;
int g_cached_rotation = -1;
int64_t g_rotation_read_ns = 0;

JNIEnv* attach_jni_thread(JavaVM* vm, bool& attached) {
    attached = false;
    if (!vm) return nullptr;
    JNIEnv* env = nullptr;
    const jint status = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_OK) return env;
    if (status != JNI_EDETACHED || vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    attached = true;
    return env;
}

void detach_jni_thread(JavaVM* vm, bool attached) {
    if (attached) vm->DetachCurrentThread();
}

ASensorManager* sensor_manager_for_activity(android_app* app) {
    if (!app || !app->activity || !app->activity->vm || !app->activity->clazz) return nullptr;
    bool attached = false;
    JNIEnv* env = attach_jni_thread(app->activity->vm, attached);
    if (!env) {
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: could not access Java VM for sensor manager");
        return nullptr;
    }
    if (env->PushLocalFrame(8) < 0) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        detach_jni_thread(app->activity->vm, attached);
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: could not allocate JNI locals for sensor manager");
        return nullptr;
    }

    jclass activity_class = env->GetObjectClass(app->activity->clazz);
    jmethodID get_package_name = activity_class
        ? env->GetMethodID(activity_class, "getPackageName", "()Ljava/lang/String;")
        : nullptr;
    jstring package_name = get_package_name
        ? static_cast<jstring>(env->CallObjectMethod(app->activity->clazz, get_package_name))
        : nullptr;
    ASensorManager* manager = nullptr;
    const char* package_chars = package_name ? env->GetStringUTFChars(package_name, nullptr) : nullptr;
    if (package_chars && !env->ExceptionCheck())
        manager = ASensorManager_getInstanceForPackage(package_chars);
    if (package_chars) env->ReleaseStringUTFChars(package_name, package_chars);
    const bool failed = !manager || env->ExceptionCheck();
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    detach_jni_thread(app->activity->vm, attached);
    if (failed)
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: could not get package-specific sensor manager");
    return manager;
}

int display_rotation() {
    const int64_t now = int64_t(monotonic_ns());
    if (g_cached_rotation >= 0 && now - g_rotation_read_ns < kRotationCacheNs) return g_cached_rotation;
    if (!g_motion_app || !g_motion_app->activity || !g_motion_app->activity->vm || !g_motion_app->activity->clazz)
        return 0;

    bool attached = false;
    JNIEnv* env = attach_jni_thread(g_motion_app->activity->vm, attached);
    if (!env)
        return g_cached_rotation >= 0 ? g_cached_rotation : 0;
    if (env->PushLocalFrame(12) < 0) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        detach_jni_thread(g_motion_app->activity->vm, attached);
        return g_cached_rotation >= 0 ? g_cached_rotation : 0;
    }

    int rotation = g_cached_rotation >= 0 ? g_cached_rotation : 0;
    jobject activity = g_motion_app->activity->clazz;
    jclass activity_class = env->GetObjectClass(activity);
    jmethodID get_window_manager = activity_class
        ? env->GetMethodID(activity_class, "getWindowManager", "()Landroid/view/WindowManager;")
        : nullptr;
    jobject window_manager = get_window_manager
        ? env->CallObjectMethod(activity, get_window_manager)
        : nullptr;
    jclass window_manager_class = window_manager ? env->GetObjectClass(window_manager) : nullptr;
    jmethodID get_default_display = window_manager_class
        ? env->GetMethodID(window_manager_class, "getDefaultDisplay", "()Landroid/view/Display;")
        : nullptr;
    jobject display = get_default_display
        ? env->CallObjectMethod(window_manager, get_default_display)
        : nullptr;
    jclass display_class = display ? env->GetObjectClass(display) : nullptr;
    jmethodID get_rotation = display_class ? env->GetMethodID(display_class, "getRotation", "()I") : nullptr;
    bool success = get_rotation && !env->ExceptionCheck();
    if (success) {
        rotation = env->CallIntMethod(display, get_rotation);
        success = !env->ExceptionCheck();
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    detach_jni_thread(g_motion_app->activity->vm, attached);
    static bool logged_rotation_failure = false;
    if (!success && !logged_rotation_failure) {
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: could not read display rotation; keeping last known orientation");
        logged_rotation_failure = true;
    }
    g_cached_rotation = rotation;
    g_rotation_read_ns = now;
    return rotation;
}

void stop_motion_sensors() {
    if (!g_sensor_queue) {
        g_motion_app = nullptr;
        return;
    }
    if (g_gyro_sensor) {
        const int result = ASensorEventQueue_disableSensor(g_sensor_queue, g_gyro_sensor);
        if (result != 0) __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: disabling gyroscope failed (%d)", result);
    }
    if (g_accel_sensor) {
        const int result = ASensorEventQueue_disableSensor(g_sensor_queue, g_accel_sensor);
        if (result != 0) __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: disabling accelerometer failed (%d)", result);
    }
    const int result = ASensorManager_destroyEventQueue(g_sensor_manager, g_sensor_queue);
    if (result != 0)
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: destroying sensor queue failed (%d)", result);
    g_sensor_queue = nullptr;
    g_gyro_sensor = nullptr;
    g_accel_sensor = nullptr;
    g_motion_app = nullptr;
}

}  // namespace

void motion_sensor_set_running(android_app* app, bool running) {
    if (!running) {
        stop_motion_sensors();
        return;
    }
    if (g_sensor_queue || !app || !app->activity) return;
    const char* enabled = std::getenv("NX_MOTION");
    if (enabled && std::strcmp(enabled, "0") == 0) return;

    g_sensor_manager = sensor_manager_for_activity(app);
    if (!g_sensor_manager) {
        __android_log_print(ANDROID_LOG_INFO, "p5r", "motion: sensor manager unavailable; using stick/touch fallback");
        return;
    }
    g_gyro_sensor = ASensorManager_getDefaultSensor(g_sensor_manager, ASENSOR_TYPE_GYROSCOPE);
    g_accel_sensor = ASensorManager_getDefaultSensor(g_sensor_manager, ASENSOR_TYPE_ACCELEROMETER);
    if (!g_gyro_sensor || !g_accel_sensor) {
        __android_log_print(ANDROID_LOG_INFO, "p5r", "motion: gyroscope or accelerometer unavailable; using stick/touch fallback");
        g_gyro_sensor = nullptr;
        g_accel_sensor = nullptr;
        return;
    }

    g_sensor_queue = ASensorManager_createEventQueue(g_sensor_manager, app->looper, kMotionLooperId, nullptr, nullptr);
    if (!g_sensor_queue) {
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: creating sensor event queue failed; using stick/touch fallback");
        g_gyro_sensor = nullptr;
        g_accel_sensor = nullptr;
        return;
    }
    const int gyro_result = ASensorEventQueue_enableSensor(g_sensor_queue, g_gyro_sensor);
    const int accel_result = ASensorEventQueue_enableSensor(g_sensor_queue, g_accel_sensor);
    if (gyro_result != 0 || accel_result != 0) {
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: enabling sensors failed (gyro=%d accel=%d); using stick/touch fallback",
                            gyro_result, accel_result);
        stop_motion_sensors();
        return;
    }
    const int gyro_rate = ASensorEventQueue_setEventRate(g_sensor_queue, g_gyro_sensor, kSensorRateUs);
    const int accel_rate = ASensorEventQueue_setEventRate(g_sensor_queue, g_accel_sensor, kSensorRateUs);
    if (gyro_rate != 0 || accel_rate != 0)
        __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: sensor rate hint failed (gyro=%d accel=%d)",
                            gyro_rate, accel_rate);
    g_motion_app = app;
    g_cached_rotation = -1;
    g_rotation_read_ns = 0;
    __android_log_print(ANDROID_LOG_INFO, "p5r", "motion: gyroscope and accelerometer registered at a 100 Hz hint");
}

void motion_sensor_process_events() {
    if (!g_sensor_queue) return;
    ASensorEvent events[16];
    for (;;) {
        const int pending = ASensorEventQueue_hasEvents(g_sensor_queue);
        if (pending == 0) break;
        if (pending < 0) {
            __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: checking sensor queue failed (%d)", pending);
            break;
        }
        const ssize_t count = ASensorEventQueue_getEvents(g_sensor_queue, events, 16);
        if (count < 0) {
            __android_log_print(ANDROID_LOG_WARN, "p5r", "motion: reading sensor events failed (%zd)", count);
            break;
        }
        if (count == 0) break;
        for (ssize_t i = 0; i < count; ++i) {
            const ASensorEvent& event = events[i];
            if (event.type != ASENSOR_TYPE_GYROSCOPE && event.type != ASENSOR_TYPE_ACCELEROMETER) continue;
            sixaxis_motion_sensor_event(event.type == ASENSOR_TYPE_GYROSCOPE, event.vector.x, event.vector.y,
                                        event.vector.z, event.timestamp, display_rotation());
        }
    }
}

}  // namespace nx::plat
