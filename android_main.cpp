/***************************************************************************************
* Android front-end for Floating Sandbox (GameLib).
* Replaces the wxWidgets UI / SFML audio / DevIL image loading of the desktop build.
***************************************************************************************/
#include <jni.h>
#include <android/log.h>
#include <unistd.h>

#include "GameLib/GameController.h"
#include "GameLib/GameException.h"
#include "GameLib/AndroidBridge.h"
#include "GameLib/GameOpenGL.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FloatingSandbox", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FloatingSandbox", __VA_ARGS__)

namespace {

//////////////////////////////////////////////////////////////////////////////////
// JNI plumbing
//////////////////////////////////////////////////////////////////////////////////

JavaVM * gVm = nullptr;
jclass gNative = nullptr;
jmethodID gMidDecode, gMidPlayMSU, gMidPlayU, gMidLoop, gMidMusic, gMidReady, gMidShipResult;

JNIEnv * Env()
{
    JNIEnv * env = nullptr;
    if (gVm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK)
    {
        gVm->AttachCurrentThread(&env, nullptr);
    }
    return env;
}

void CallPlayMSU(char const * type, char const * element, int size, bool underwater, float volume)
{
    JNIEnv * env = Env();
    jstring t = env->NewStringUTF(type);
    jstring e = env->NewStringUTF(element);
    env->CallStaticVoidMethod(gNative, gMidPlayMSU, t, e, size, static_cast<jboolean>(underwater), volume);
    env->DeleteLocalRef(t);
    env->DeleteLocalRef(e);
}

void CallPlayU(char const * name, bool underwater, float volume)
{
    JNIEnv * env = Env();
    jstring n = env->NewStringUTF(name);
    env->CallStaticVoidMethod(gNative, gMidPlayU, n, static_cast<jboolean>(underwater), volume);
    env->DeleteLocalRef(n);
}

void CallLoop(char const * name, bool on)
{
    JNIEnv * env = Env();
    jstring n = env->NewStringUTF(name);
    env->CallStaticVoidMethod(gNative, gMidLoop, n, static_cast<jboolean>(on));
    env->DeleteLocalRef(n);
}

void CallMusic(bool on)
{
    Env()->CallStaticVoidMethod(gNative, gMidMusic, static_cast<jboolean>(on));
}

} // anonymous namespace

bool AndroidDecodeImage(std::string const & path, int & width, int & height, std::vector<uint32_t> & argb)
{
    JNIEnv * env = Env();
    jstring js = env->NewStringUTF(path.c_str());
    jintArray arr = static_cast<jintArray>(env->CallStaticObjectMethod(gNative, gMidDecode, js));
    env->DeleteLocalRef(js);
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        return false;
    }
    if (nullptr == arr)
        return false;

    jsize const len = env->GetArrayLength(arr);
    if (len < 2)
    {
        env->DeleteLocalRef(arr);
        return false;
    }

    std::vector<jint> tmp(static_cast<size_t>(len));
    env->GetIntArrayRegion(arr, 0, len, tmp.data());
    env->DeleteLocalRef(arr);

    width = tmp[0];
    height = tmp[1];
    argb.resize(static_cast<size_t>(len) - 2);
    for (size_t i = 0; i < argb.size(); ++i)
        argb[i] = static_cast<uint32_t>(tmp[i + 2]);

    return width > 0 && height > 0 && static_cast<size_t>(width) * height == argb.size();
}

namespace {

//////////////////////////////////////////////////////////////////////////////////
// Sound: translates game events into calls to the Java SoundEngine
//////////////////////////////////////////////////////////////////////////////////

class SoundHandler : public IGameEventHandler
{
public:

    void OnGameReset() override
    {
        mSlowFuse.clear();
        mFastFuse.clear();
        UpdateFuseLoops();
        CallLoop("saw", false);
        CallLoop("saw_underwater", false);
        CallLoop("draw", false);
        CallLoop("swirl", false);
        CallMusic(false);
    }

    void OnDestroy(Material const * material, bool isUnderwater, unsigned int size) override
    {
        PlayMSU("destroy", material, size, isUnderwater);
    }

    void OnStress(Material const * material, bool isUnderwater, unsigned int size) override
    {
        PlayMSU("stress", material, size, isUnderwater);
    }

    void OnBreak(Material const * material, bool isUnderwater, unsigned int size) override
    {
        PlayMSU("break", material, size, isUnderwater);
    }

    void OnSaw(std::optional<bool> isUnderwater) override
    {
        if (isUnderwater)
        {
            CallLoop(*isUnderwater ? "saw_underwater" : "saw", true);
            CallLoop(*isUnderwater ? "saw" : "saw_underwater", false);
        }
        else
        {
            CallLoop("saw", false);
            CallLoop("saw_underwater", false);
        }
    }

    void OnDraw(std::optional<bool> isUnderwater) override
    {
        CallLoop("draw", isUnderwater.has_value());
    }

    void OnSwirl(std::optional<bool> isUnderwater) override
    {
        CallLoop("swirl", isUnderwater.has_value());
    }

    void OnPinToggled(bool isPinned, bool isUnderwater) override
    {
        CallPlayU(isPinned ? "pinpoint" : "unpinpoint", isUnderwater, 1.0f);
    }

    void OnSinkingBegin(unsigned int /*shipId*/) override
    {
        CallMusic(true);
    }

    void OnBombPlaced(ObjectId /*bombId*/, BombType /*bombType*/, bool isUnderwater) override
    {
        CallPlayU("bombattached", isUnderwater, 1.0f);
    }

    void OnBombRemoved(ObjectId /*bombId*/, BombType /*bombType*/, std::optional<bool> isUnderwater) override
    {
        if (isUnderwater)
            CallPlayU("bombdetached", *isUnderwater, 1.0f);
    }

    void OnBombExplosion(bool isUnderwater, unsigned int size) override
    {
        CallPlayU("explosion", isUnderwater, std::min(1.0f, std::max(1.0f, 0.3f * size)));
    }

    void OnRCBombPing(bool isUnderwater, unsigned int size) override
    {
        CallPlayU("rcbombping", isUnderwater, std::min(1.0f, std::max(1.0f, 0.3f * size)));
    }

    void OnTimerBombFuse(ObjectId bombId, std::optional<bool> isFast) override
    {
        Erase(mSlowFuse, bombId);
        Erase(mFastFuse, bombId);
        if (isFast)
        {
            (*isFast ? mFastFuse : mSlowFuse).push_back(bombId);
        }
        UpdateFuseLoops();
    }

    void OnTimerBombDefused(bool isUnderwater, unsigned int /*size*/) override
    {
        CallPlayU("timerbombdefused", isUnderwater, 1.0f);
    }

private:

    static void Erase(std::vector<ObjectId> & v, ObjectId const & id)
    {
        v.erase(std::remove(v.begin(), v.end(), id), v.end());
    }

    void UpdateFuseLoops()
    {
        CallLoop("timerbombfastfuse", !mFastFuse.empty());
        CallLoop("timerbombslowfuse", !mSlowFuse.empty());
    }

    void PlayMSU(char const * type, Material const * material, unsigned int size, bool isUnderwater)
    {
        if (nullptr == material || !material->Sound)
            return;

        char const * element = "metal";
        switch (material->Sound->ElementType)
        {
            case Material::SoundProperties::SoundElementType::Cable: element = "cable"; break;
            case Material::SoundProperties::SoundElementType::Glass: element = "glass"; break;
            case Material::SoundProperties::SoundElementType::Metal: element = "metal"; break;
            case Material::SoundProperties::SoundElementType::Wood: element = "wood"; break;
        }

        int const sizeType = (size < 2) ? 0 : ((size < 10) ? 1 : 2);
        CallPlayMSU(type, element, sizeType, isUnderwater, 0.5f);
    }

    std::vector<ObjectId> mSlowFuse;
    std::vector<ObjectId> mFastFuse;
};

//////////////////////////////////////////////////////////////////////////////////
// Game state
//////////////////////////////////////////////////////////////////////////////////

enum ToolId { Smash = 0, Saw = 1, Grab = 2, Swirl = 3, Pin = 4, TimerBomb = 5, RCBomb = 6, Move = 7 };

struct Setting
{
    std::string name;
    std::function<float()> get;
    std::function<void(float)> set;
    float min;
    float max;
    int kind; // 0 = linear, 1 = exponential around 1.0 (Strength)
};

std::mutex gMutex;
std::unique_ptr<GameController> gController;
std::shared_ptr<ResourceLoader> gResourceLoader;
std::unique_ptr<SoundHandler> gSound;
std::vector<Setting> gSettings;
std::vector<std::function<void()>> gPending; // executed on the GL thread
bool gPaused = false;
int gWidth = 0, gHeight = 0;
std::string gLastShip;

// Input state
int gTool = Smash;
bool gDown = false;
bool gMinus = false; // equivalent of holding Shift for Grab/Swirl
vec2f gPos, gPrevPos, gSawPrev, gCumPrevPos;
std::chrono::steady_clock::time_point gCumPrevTs;
std::chrono::microseconds gCumulated(0);

std::chrono::steady_clock::time_point gLastFrame;
double gStepAccumulator = 0.0;

void BuildSettings()
{
    gSettings.clear();
    GameController * c = gController.get();

#define LIN(NAME, GET, SET, MIN, MAX, KIND) \
    gSettings.push_back(Setting{ NAME, [c]() { return c->GET(); }, [c](float v) { c->SET(v); }, c->MIN(), c->MAX(), KIND })

    LIN("Stiffness Adjust", GetStiffnessAdjustment, SetStiffnessAdjustment, GetMinStiffnessAdjustment, GetMaxStiffnessAdjustment, 0);
    LIN("Strength Adjust", GetStrengthAdjustment, SetStrengthAdjustment, GetMinStrengthAdjustment, GetMaxStrengthAdjustment, 1);
    LIN("Buoyancy Adjust", GetBuoyancyAdjustment, SetBuoyancyAdjustment, GetMinBuoyancyAdjustment, GetMaxBuoyancyAdjustment, 0);
    LIN("Water Pressure Adjust", GetWaterPressureAdjustment, SetWaterPressureAdjustment, GetMinWaterPressureAdjustment, GetMaxWaterPressureAdjustment, 0);
    LIN("Wave Height", GetWaveHeight, SetWaveHeight, GetMinWaveHeight, GetMaxWaveHeight, 0);
    LIN("Sea Depth", GetSeaDepth, SetSeaDepth, GetMinSeaDepth, GetMaxSeaDepth, 0);
    LIN("Destroy Radius", GetDestroyRadius, SetDestroyRadius, GetMinDestroyRadius, GetMaxDestroyRadius, 0);
    LIN("Bomb Blast Radius", GetBombBlastRadius, SetBombBlastRadius, GetMinBombBlastRadius, GetMaxBombBlastRadius, 0);
#undef LIN

    gSettings.push_back(Setting{ "Ambient Light", [c]() { return c->GetAmbientLightIntensity(); }, [c](float v) { c->SetAmbientLightIntensity(v); }, 0.0f, 1.0f, 0 });
    gSettings.push_back(Setting{ "Water Transparency", [c]() { return c->GetWaterTransparency(); }, [c](float v) { c->SetWaterTransparency(v); }, 0.0f, 1.0f, 0 });
    gSettings.push_back(Setting{ "Light Diffusion", [c]() { return c->GetLightDiffusionAdjustment(); }, [c](float v) { c->SetLightDiffusionAdjustment(v); }, 0.0f, 1.0f, 0 });
}

void ReportShipResult(std::string const & error)
{
    JNIEnv * env = Env();
    jstring s = error.empty() ? nullptr : env->NewStringUTF(error.c_str());
    env->CallStaticVoidMethod(gNative, gMidShipResult, s);
    if (s) env->DeleteLocalRef(s);
}

void DoLoadShip(std::string const & path, bool add)
{
    try
    {
        if (add)
            gController->AddShip(path);
        else
            gController->ResetAndLoadShip(path);
        gLastShip = path;
        ReportShipResult("");
    }
    catch (std::exception const & e)
    {
        LOGE("Ship load failed: %s", e.what());
        ReportShipResult(e.what());
    }
}

float StrengthMultiplier(std::chrono::microseconds const & t, float maxMultiplier)
{
    float const ms = static_cast<float>(std::chrono::duration_cast<std::chrono::milliseconds>(t).count());
    return 1.0f + (maxMultiplier - 1.0f) * std::min(1.0f, ms / 5000.0f);
}

void UpdateTools()
{
    if (!gDown || !gController)
        return;

    if (gTool != Smash && gTool != Grab && gTool != Swirl)
        return;

    // Accumulate time only while the finger is not moving (same logic as desktop ContinuousTool)
    auto const now = std::chrono::steady_clock::now();
    if (gCumPrevPos == gPos)
    {
        gCumulated += std::chrono::duration_cast<std::chrono::microseconds>(now - gCumPrevTs);
    }
    gCumPrevPos = gPos;
    gCumPrevTs = now;

    if (gTool == Smash)
    {
        gController->DestroyAt(gPos, StrengthMultiplier(gCumulated, 10.0f));
    }
    else
    {
        float const m = StrengthMultiplier(gCumulated, 20.0f);
        if (gTool == Grab)
            gController->DrawTo(gPos, gMinus ? -m : m);
        else
            gController->SwirlAt(gPos, gMinus ? -m : m);
    }
}

void EndStroke()
{
    if (!gDown)
        return;
    gDown = false;

    if (!gController)
        return;

    auto h = gController->GetGameEventHandler();
    if (gTool == Saw) h->OnSaw(std::nullopt);
    else if (gTool == Grab) h->OnDraw(std::nullopt);
    else if (gTool == Swirl) h->OnSwirl(std::nullopt);
}

} // anonymous namespace

//////////////////////////////////////////////////////////////////////////////////
// JNI entry points (class com.floatingsandbox.mobile.Native)
//////////////////////////////////////////////////////////////////////////////////

#define JNI(RET, NAME) extern "C" JNIEXPORT RET JNICALL Java_com_floatingsandbox_mobile_Native_##NAME

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM * vm, void *)
{
    gVm = vm;
    JNIEnv * env = nullptr;
    vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    jclass local = env->FindClass("com/floatingsandbox/mobile/Native");
    gNative = static_cast<jclass>(env->NewGlobalRef(local));
    gMidDecode = env->GetStaticMethodID(gNative, "decodeImage", "(Ljava/lang/String;)[I");
    gMidPlayMSU = env->GetStaticMethodID(gNative, "playMSU", "(Ljava/lang/String;Ljava/lang/String;IZF)V");
    gMidPlayU = env->GetStaticMethodID(gNative, "playU", "(Ljava/lang/String;ZF)V");
    gMidLoop = env->GetStaticMethodID(gNative, "loop", "(Ljava/lang/String;Z)V");
    gMidMusic = env->GetStaticMethodID(gNative, "music", "(Z)V");
    gMidReady = env->GetStaticMethodID(gNative, "onReady", "()V");
    gMidShipResult = env->GetStaticMethodID(gNative, "onShipResult", "(Ljava/lang/String;)V");
    return JNI_VERSION_1_6;
}

JNI(void, init)(JNIEnv * env, jclass, jstring dataDir)
{
    char const * dir = env->GetStringUTFChars(dataDir, nullptr);
    if (0 != chdir(dir))
        LOGE("chdir(%s) failed", dir);
    env->ReleaseStringUTFChars(dataDir, dir);
}

JNI(void, surfaceCreated)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);

    // (Re)create everything: a new GL context invalidates all GL objects
    std::string const lastShip = gLastShip;
    gDown = false;
    gController.reset();
    gSound.reset();
    gSettings.clear();

    try
    {
        GameOpenGL::InitOpenGL();

        gResourceLoader = std::make_shared<ResourceLoader>();
        gController = GameController::Create(gResourceLoader, [](float, std::string const &) {});

        gSound = std::make_unique<SoundHandler>();
        gController->RegisterGameEventHandler(gSound.get());

        BuildSettings();

        if (gWidth > 0)
            gController->SetCanvasSize(gWidth, gHeight);

        std::string ship = lastShip.empty()
            ? gResourceLoader->GetDefaultShipDefinitionFilePath().string()
            : lastShip;
        DoLoadShip(ship, false);

        gLastFrame = std::chrono::steady_clock::now();
        gStepAccumulator = 0.0;

        Env()->CallStaticVoidMethod(gNative, gMidReady);
    }
    catch (std::exception const & e)
    {
        LOGE("Game init failed: %s", e.what());
        ReportShipResult(std::string("Init failed: ") + e.what());
    }
}

JNI(void, surfaceChanged)(JNIEnv *, jclass, jint w, jint h)
{
    std::lock_guard<std::mutex> lock(gMutex);
    gWidth = w;
    gHeight = h;
    glViewport(0, 0, w, h);
    if (gController)
        gController->SetCanvasSize(w, h);
}

JNI(void, drawFrame)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController)
    {
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    // Pending GL-thread work (ship loading)
    if (!gPending.empty())
    {
        auto work = std::move(gPending);
        gPending.clear();
        for (auto & w : work)
            w();
    }

    try
    {
        UpdateTools();

        // Fixed-rate simulation (60 Hz) regardless of display refresh rate
        auto const now = std::chrono::steady_clock::now();
        double const dt = std::chrono::duration<double>(now - gLastFrame).count();
        gLastFrame = now;

        if (!gPaused)
        {
            constexpr double Step = 1.0 / 60.0;
            gStepAccumulator = std::min(gStepAccumulator + dt, 0.1);
            int steps = 0;
            while (gStepAccumulator >= Step && steps < 3)
            {
                gController->DoStep();
                gStepAccumulator -= Step;
                ++steps;
            }
        }

        gController->Render();
    }
    catch (std::exception const & e)
    {
        LOGE("Frame error: %s", e.what());
    }
}

JNI(void, touchDown)(JNIEnv *, jclass, jfloat x, jfloat y)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController)
        return;

    gDown = true;
    gPos = gPrevPos = vec2f(x, y);
    gCumulated = std::chrono::microseconds(0);
    gCumPrevPos = gPos;
    gCumPrevTs = std::chrono::steady_clock::now();

    auto h = gController->GetGameEventHandler();
    switch (gTool)
    {
        case Saw:
            gSawPrev = gPos;
            h->OnSaw(gController->IsUnderwater(gPos));
            break;
        case Grab:
            h->OnDraw(gController->IsUnderwater(gPos));
            break;
        case Swirl:
            h->OnSwirl(gController->IsUnderwater(gPos));
            break;
        case Pin:
            gController->TogglePinAt(gPos);
            break;
        case TimerBomb:
            gController->ToggleTimerBombAt(gPos);
            break;
        case RCBomb:
            gController->ToggleRCBombAt(gPos);
            break;
        default:
            break;
    }
}

JNI(void, touchMove)(JNIEnv *, jclass, jfloat x, jfloat y)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController || !gDown)
        return;

    gPrevPos = gPos;
    gPos = vec2f(x, y);

    auto h = gController->GetGameEventHandler();
    switch (gTool)
    {
        case Move:
            gController->PanImmediate(gPrevPos - gPos);
            break;
        case Saw:
            gController->SawThrough(gSawPrev, gPos);
            gSawPrev = gPos;
            h->OnSaw(gController->IsUnderwater(gPos));
            break;
        case Grab:
            h->OnDraw(gController->IsUnderwater(gPos));
            break;
        case Swirl:
            h->OnSwirl(gController->IsUnderwater(gPos));
            break;
        default:
            break;
    }
}

JNI(void, touchUp)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    EndStroke();
}

JNI(void, gesture)(JNIEnv *, jclass, jfloat panDx, jfloat panDy, jfloat zoomFactor)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController)
        return;

    if (panDx != 0.0f || panDy != 0.0f)
        gController->PanImmediate(vec2f(panDx, panDy));
    if (std::fabs(zoomFactor - 1.0f) > 0.001f)
        gController->AdjustZoom(zoomFactor);
}

JNI(void, setTool)(JNIEnv *, jclass, jint tool)
{
    std::lock_guard<std::mutex> lock(gMutex);
    EndStroke();
    gTool = tool;
}

JNI(void, setMinus)(JNIEnv *, jclass, jboolean minus)
{
    std::lock_guard<std::mutex> lock(gMutex);
    gMinus = minus;
}

JNI(void, detonate)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (gController)
        gController->DetonateRCBombs();
}

JNI(void, setPaused)(JNIEnv *, jclass, jboolean paused)
{
    std::lock_guard<std::mutex> lock(gMutex);
    gPaused = paused;
    gLastFrame = std::chrono::steady_clock::now();
}

JNI(void, resetView)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (gController)
    {
        gController->ResetPan();
        gController->ResetZoom();
    }
}

JNI(void, loadShip)(JNIEnv * env, jclass, jstring path, jboolean add)
{
    char const * p = env->GetStringUTFChars(path, nullptr);
    std::string const sp(p);
    env->ReleaseStringUTFChars(path, p);

    std::lock_guard<std::mutex> lock(gMutex);
    gPending.push_back([sp, add]() { DoLoadShip(sp, add); });
}

JNI(void, reloadShip)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    std::string const sp = gLastShip;
    if (!sp.empty())
        gPending.push_back([sp]() { DoLoadShip(sp, false); });
}

JNI(jobjectArray, settingNames)(JNIEnv * env, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    jclass strCls = env->FindClass("java/lang/String");
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(gSettings.size()), strCls, nullptr);
    for (size_t i = 0; i < gSettings.size(); ++i)
    {
        jstring s = env->NewStringUTF(gSettings[i].name.c_str());
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), s);
        env->DeleteLocalRef(s);
    }
    return arr;
}

// Flat array: [min, max, kind, value] per setting
JNI(jfloatArray, settingInfo)(JNIEnv * env, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    std::vector<jfloat> v;
    for (auto const & s : gSettings)
    {
        v.push_back(s.min);
        v.push_back(s.max);
        v.push_back(static_cast<float>(s.kind));
        v.push_back(s.get());
    }
    jfloatArray arr = env->NewFloatArray(static_cast<jsize>(v.size()));
    env->SetFloatArrayRegion(arr, 0, static_cast<jsize>(v.size()), v.data());
    return arr;
}

JNI(void, setSetting)(JNIEnv *, jclass, jint index, jfloat value)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (index >= 0 && static_cast<size_t>(index) < gSettings.size())
        gSettings[static_cast<size_t>(index)].set(value);
}

// flag: 0 = ultra-violent, 1 = see ship through water, 2 = show stress
JNI(jboolean, getFlag)(JNIEnv *, jclass, jint flag)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController) return JNI_FALSE;
    switch (flag)
    {
        case 0: return gController->GetUltraViolentMode();
        case 1: return gController->GetShowShipThroughWater();
        case 2: return gController->GetShowShipStress();
    }
    return JNI_FALSE;
}

JNI(void, setFlag)(JNIEnv *, jclass, jint flag, jboolean value)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController) return;
    switch (flag)
    {
        case 0: gController->SetUltraViolentMode(value); break;
        case 1: gController->SetShowShipThroughWater(value); break;
        case 2: gController->SetShowShipStress(value); break;
    }
}

// 0 = Points, 1 = Springs, 2 = Structure, 3 = Texture
JNI(jint, getRenderMode)(JNIEnv *, jclass)
{
    std::lock_guard<std::mutex> lock(gMutex);
    return gController ? static_cast<jint>(gController->GetShipRenderMode()) : 3;
}

JNI(void, setRenderMode)(JNIEnv *, jclass, jint mode)
{
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gController) return;
    ShipRenderMode m = ShipRenderMode::Texture;
    switch (mode)
    {
        case 0: m = ShipRenderMode::Points; break;
        case 1: m = ShipRenderMode::Springs; break;
        case 2: m = ShipRenderMode::Structure; break;
        default: m = ShipRenderMode::Texture; break;
    }
    gController->SetShipRenderMode(m);
}
