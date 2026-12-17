// JNI bridge between the app (Kotlin, class com.finnfreitag.stitchscan.NativeLib)
// and the StitchScan core. Options and results are exchanged as JSON strings.
#include <jni.h>

#include <opencv2/core.hpp>

#include <sstream>
#include <string>

#include "stitchscan/stitchscan.hpp"

using namespace stitchscan;

namespace {

std::string str(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r(c);
    env->ReleaseStringUTFChars(s, c);
    return r;
}

std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') {
            o += "\\n";
            continue;
        }
        o += c;
    }
    return o;
}

// Progress callback into Kotlin: interface NativeLib.Progress { boolean onProgress(double, String) }
struct Callback {
    JNIEnv* env;
    jobject obj;
    jmethodID mid = nullptr;
    Callback(JNIEnv* e, jobject o) : env(e), obj(o) {
        if (obj) {
            jclass c = env->GetObjectClass(obj);
            mid = env->GetMethodID(c, "onProgress", "(DLjava/lang/String;)Z");
            env->DeleteLocalRef(c);
        }
    }
    ProgressFn fn() {
        return [this](double f, const std::string& stage) -> bool {
            if (!mid) return true;
            jstring s = env->NewStringUTF(stage.c_str());
            jboolean r = env->CallBooleanMethod(obj, mid, (jdouble)f, s);
            env->DeleteLocalRef(s);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                return false;
            }
            return r == JNI_TRUE;
        };
    }
};

cv::FileStorage parseJson(const std::string& json) {
    return cv::FileStorage(json, cv::FileStorage::READ | cv::FileStorage::MEMORY |
                                     cv::FileStorage::FORMAT_JSON);
}

template <typename T>
void rd(const cv::FileNode& n, const char* k, T& v) {
    if (!n[k].empty()) v = (T)(double)n[k];
}
void rdB(const cv::FileNode& n, const char* k, bool& v) {
    if (!n[k].empty()) v = (int)n[k] != 0;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL Java_com_finnfreitag_stitchscan_NativeLib_version(JNIEnv* env, jclass) {
    return env->NewStringUTF(version().c_str());
}

// manifest: {"images":[{"path","focal35","focalPx","row","col","seq","focusDistance"}], "options":{...}}
JNIEXPORT jstring JNICALL Java_com_finnfreitag_stitchscan_NativeLib_analyze(
    JNIEnv* env, jclass, jstring jmanifest, jstring jalign, jstring jpreview, jobject cb) {
    std::string out;
    try {
        cv::FileStorage fs = parseJson(str(env, jmanifest));
        std::vector<InputImage> imgs;
        for (const auto& n : fs["images"]) {
            InputImage im;
            im.path = (std::string)n["path"];
            rd(n, "focal35", im.focal35);
            rd(n, "focalPx", im.focalPx);
            rd(n, "row", im.gridRow);
            rd(n, "col", im.gridCol);
            rd(n, "seq", im.sequence);
            rd(n, "focusDistance", im.focusDistanceM);
            imgs.push_back(im);
        }
        AnalyzeOptions o;
        cv::FileNode on = fs["options"];
        if (!on.empty()) {
            rd(on, "registrationMaxDim", o.registrationMaxDim);
            rd(on, "maxFeatures", o.maxFeatures);
            rdB(on, "estimateDistortion", o.estimateDistortion);
            rdB(on, "estimateFocal", o.estimateFocal);
            rdB(on, "estimateRelief", o.estimateRelief);
            rdB(on, "meshDeghost", o.meshDeghost);
            rdB(on, "glareRemoval", o.glareRemoval);
            rdB(on, "flattenIllumination", o.flattenIllumination);
            rdB(on, "autoCrop", o.autoCrop);
            rdB(on, "autoStraighten", o.autoStraighten);
            rd(on, "threads", o.threads);
        }
        Callback c(env, cb);
        AnalyzeResult r = analyze(imgs, o, str(env, jalign), str(env, jpreview), c.fn());
        std::ostringstream w;
        w << "{\"ok\":" << (r.ok ? "true" : "false") << ",\"error\":\"" << esc(r.error)
          << "\",\"warnings\":[";
        for (size_t i = 0; i < r.warnings.size(); ++i)
            w << (i ? "," : "") << "\"" << esc(r.warnings[i]) << "\"";
        w << "],\"imagesUsed\":" << r.imagesUsed << ",\"imagesTotal\":" << r.imagesTotal
          << ",\"rmsPx\":" << r.rmsReprojPx << ",\"rmsMeshPx\":" << r.rmsAfterMeshPx
          << ",\"focalPx\":" << r.focalPx << ",\"documentFound\":"
          << (r.documentFound ? "true" : "false") << ",\"width\":" << r.nativeWidth
          << ",\"height\":" << r.nativeHeight << ",\"widthMM\":" << r.widthMM
          << ",\"heightMM\":" << r.heightMM << "}";
        out = w.str();
    } catch (const std::exception& e) {
        out = std::string("{\"ok\":false,\"error\":\"") + esc(e.what()) + "\"}";
    }
    return env->NewStringUTF(out.c_str());
}

// options: {"out","preview","tiles","mode":"true"|"scan","scale","maxMegapixels","rotate","crop",
//           "quality","widthMM","cacheMB","threads","sharpen"}
JNIEXPORT jstring JNICALL Java_com_finnfreitag_stitchscan_NativeLib_render(
    JNIEnv* env, jclass, jstring jalign, jstring joptions, jobject cb) {
    std::string out;
    try {
        cv::FileStorage fs = parseJson(str(env, joptions));
        cv::FileNode n = fs.root();
        RenderOptions o;
        o.outPath = (std::string)n["out"];
        if (!n["preview"].empty()) o.previewPath = (std::string)n["preview"];
        if (!n["tiles"].empty()) o.tilesPath = (std::string)n["tiles"];
        if (!n["mode"].empty()) o.colorMode = (std::string)n["mode"] == "scan" ? ColorMode::ScanLook : ColorMode::TrueColor;
        rd(n, "scale", o.scale);
        rd(n, "maxMegapixels", o.maxMegapixels);
        rd(n, "rotate", o.rotate90);
        rdB(n, "crop", o.crop);
        rd(n, "quality", o.jpegQuality);
        rd(n, "widthMM", o.knownWidthMM);
        rd(n, "threads", o.threads);
        rdB(n, "sharpen", o.sharpen);
        if (!n["cacheMB"].empty()) o.cacheBytes = size_t((double)n["cacheMB"]) << 20;
        Callback c(env, cb);
        RenderResult r = render(str(env, jalign), o, c.fn());
        std::ostringstream w;
        w << "{\"ok\":" << (r.ok ? "true" : "false") << ",\"error\":\"" << esc(r.error)
          << "\",\"width\":" << r.width << ",\"height\":" << r.height << ",\"dpi\":" << r.dpi << "}";
        out = w.str();
    } catch (const std::exception& e) {
        out = std::string("{\"ok\":false,\"error\":\"") + esc(e.what()) + "\"}";
    }
    return env->NewStringUTF(out.c_str());
}

// Builds the deep zoom tile pack of an existing result image -> {"ok","error"}
JNIEXPORT jstring JNICALL Java_com_finnfreitag_stitchscan_NativeLib_makeTiles(
    JNIEnv* env, jclass, jstring jimage, jstring jtiles) {
    std::string out;
    try {
        std::string err;
        bool ok = makeTilePyramid(str(env, jimage), str(env, jtiles), err);
        out = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"error\":\"" + esc(err) + "\"}";
    } catch (const std::exception& e) {
        out = std::string("{\"ok\":false,\"error\":\"") + esc(e.what()) + "\"}";
    }
    return env->NewStringUTF(out.c_str());
}

// ---- live capture guidance
JNIEXPORT jlong JNICALL Java_com_finnfreitag_stitchscan_NativeLib_trackerCreate(JNIEnv*, jclass) {
    return reinterpret_cast<jlong>(new Tracker());
}

JNIEXPORT void JNICALL Java_com_finnfreitag_stitchscan_NativeLib_trackerDestroy(JNIEnv*, jclass, jlong h) {
    delete reinterpret_cast<Tracker*>(h);
}

// gray: direct ByteBuffer (Y plane)
JNIEXPORT void JNICALL Java_com_finnfreitag_stitchscan_NativeLib_trackerSetKeyframe(
    JNIEnv* env, jclass, jlong h, jobject buf, jint w, jint hgt, jint stride) {
    auto* p = static_cast<unsigned char*>(env->GetDirectBufferAddress(buf));
    if (p) reinterpret_cast<Tracker*>(h)->setKeyframe(p, w, hgt, stride);
}

// returns false if tracking failed; out = [dx, dy, scale, overlap, inliers]
JNIEXPORT jboolean JNICALL Java_com_finnfreitag_stitchscan_NativeLib_trackerTrack(
    JNIEnv* env, jclass, jlong h, jobject buf, jint w, jint hgt, jint stride, jdoubleArray out) {
    auto* p = static_cast<unsigned char*>(env->GetDirectBufferAddress(buf));
    if (!p) return JNI_FALSE;
    TrackResult r;
    bool ok = reinterpret_cast<Tracker*>(h)->track(p, w, hgt, stride, r);
    double v[5] = {r.dx, r.dy, r.scale, r.overlap, (double)r.inliers};
    env->SetDoubleArrayRegion(out, 0, 5, v);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jdouble JNICALL Java_com_finnfreitag_stitchscan_NativeLib_sharpness(
    JNIEnv* env, jclass, jobject buf, jint w, jint h, jint stride) {
    auto* p = static_cast<unsigned char*>(env->GetDirectBufferAddress(buf));
    return p ? sharpness(p, w, h, stride) : 0.0;
}

}  // extern "C"
