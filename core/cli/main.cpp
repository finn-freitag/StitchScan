// stitchscan-cli: command line front end used by the server.
//
//   stitchscan-cli analyze --manifest m.json --alignment a.json [--preview p.jpg]
//   stitchscan-cli render  --alignment a.json --out result.jpg [--mode true|scan]
//                          [--scale 1] [--max-mp 0] [--rotate 0] [--no-crop]
//                          [--quality 93] [--preview p.jpg] [--cache-mb 2048] [--width-mm W]
//                          [--tiles result.sstp]
//   stitchscan-cli tiles   --in result.png --out result.sstp
//
// Progress lines: "PROGRESS <0..1> <stage>"; last line: "RESULT <json>".
#include <opencv2/core.hpp>

#include <cstdio>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

#include "stitchscan/stitchscan.hpp"

using namespace stitchscan;

static std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') { o += "\\n"; continue; }
        o += c;
    }
    return o;
}

static bool progress(double f, const std::string& stage) {
    std::printf("PROGRESS %.4f %s\n", f, stage.c_str());
    std::fflush(stdout);
    return true;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: stitchscan-cli analyze|render|tiles|version ...\n");
        return 2;
    }
    std::string cmd = argv[1];
    std::map<std::string, std::string> a;
    for (int i = 2; i < argc; ++i) {
        std::string k = argv[i];
        if (k.rfind("--", 0) != 0) continue;
        if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) a[k.substr(2)] = argv[++i];
        else a[k.substr(2)] = "1";
    }
    if (cmd == "version") {
        std::printf("%s\n", version().c_str());
        return 0;
    }
    if (cmd == "analyze") {
        cv::FileStorage fs(a["manifest"], cv::FileStorage::READ);
        if (!fs.isOpened()) {
            std::printf("RESULT {\"ok\":false,\"error\":\"cannot read manifest\"}\n");
            return 1;
        }
        std::vector<InputImage> imgs;
        for (const auto& n : fs["images"]) {
            InputImage im;
            im.path = (std::string)n["path"];
            if (!n["focal35"].empty()) im.focal35 = (double)n["focal35"];
            if (!n["focalPx"].empty()) im.focalPx = (double)n["focalPx"];
            if (!n["row"].empty()) im.gridRow = (int)n["row"];
            if (!n["col"].empty()) im.gridCol = (int)n["col"];
            if (!n["seq"].empty()) im.sequence = (int)n["seq"];
            if (!n["focusDistance"].empty()) im.focusDistanceM = (double)n["focusDistance"];
            imgs.push_back(im);
        }
        AnalyzeOptions o;
        cv::FileNode on = fs["options"];
        auto rdI = [&](const char* k, int& v) { if (!on[k].empty()) v = (int)on[k]; };
        auto rdB = [&](const char* k, bool& v) { if (!on[k].empty()) v = (int)on[k] != 0; };
        if (!on.empty()) {
            rdI("registrationMaxDim", o.registrationMaxDim);
            rdI("maxFeatures", o.maxFeatures);
            rdB("estimateDistortion", o.estimateDistortion);
            rdB("estimateFocal", o.estimateFocal);
            rdB("meshDeghost", o.meshDeghost);
            rdB("estimateRelief", o.estimateRelief);
            rdI("meshCols", o.meshCols);
            rdI("meshRows", o.meshRows);
            rdB("glareRemoval", o.glareRemoval);
            rdB("flattenIllumination", o.flattenIllumination);
            rdB("autoCrop", o.autoCrop);
            rdB("autoStraighten", o.autoStraighten);
            rdI("threads", o.threads);
        }
        AnalyzeResult r = analyze(imgs, o, a["alignment"], a["preview"], progress);
        std::ostringstream w;
        w << "[";
        for (size_t i = 0; i < r.warnings.size(); ++i) w << (i ? "," : "") << "\"" << esc(r.warnings[i]) << "\"";
        w << "]";
        std::printf("RESULT {\"ok\":%s,\"error\":\"%s\",\"warnings\":%s,\"imagesUsed\":%d,"
                    "\"imagesTotal\":%d,\"rmsPx\":%.3f,\"rmsMeshPx\":%.3f,\"focalPx\":%.2f,"
                    "\"k1\":%.5f,\"k2\":%.5f,\"documentFound\":%s,\"width\":%d,\"height\":%d,\"widthMM\":%.1f,\"heightMM\":%.1f}\n",
                    r.ok ? "true" : "false", esc(r.error).c_str(), w.str().c_str(), r.imagesUsed,
                    r.imagesTotal, r.rmsReprojPx, r.rmsAfterMeshPx, r.focalPx, r.k1, r.k2,
                    r.documentFound ? "true" : "false", r.nativeWidth, r.nativeHeight, r.widthMM, r.heightMM);
        return r.ok ? 0 : 1;
    }
    if (cmd == "render") {
        RenderOptions o;
        o.outPath = a["out"];
        o.previewPath = a["preview"];
        o.tilesPath = a["tiles"];
        if (a.count("mode")) o.colorMode = a["mode"] == "scan" ? ColorMode::ScanLook : ColorMode::TrueColor;
        if (a.count("scale")) o.scale = std::stod(a["scale"]);
        if (a.count("max-mp")) o.maxMegapixels = std::stod(a["max-mp"]);
        if (a.count("rotate")) o.rotate90 = std::stoi(a["rotate"]);
        if (a.count("no-crop")) o.crop = false;
        if (a.count("quality")) o.jpegQuality = std::stoi(a["quality"]);
        if (a.count("cache-mb")) o.cacheBytes = size_t(std::stoll(a["cache-mb"])) << 20;
        if (a.count("threads")) o.threads = std::stoi(a["threads"]);
        if (a.count("width-mm")) o.knownWidthMM = std::stod(a["width-mm"]);
        RenderResult r = render(a["alignment"], o, progress);
        std::printf("RESULT {\"ok\":%s,\"error\":\"%s\",\"width\":%d,\"height\":%d,\"ppu\":%.6f,\"dpi\":%.2f}\n",
                    r.ok ? "true" : "false", esc(r.error).c_str(), r.width, r.height, r.pixelsPerUnit, r.dpi);
        return r.ok ? 0 : 1;
    }
    if (cmd == "tiles") {
        std::string err;
        bool ok = makeTilePyramid(a["in"], a["out"], err);
        std::printf("RESULT {\"ok\":%s,\"error\":\"%s\"}\n", ok ? "true" : "false", esc(err).c_str());
        return ok ? 0 : 1;
    }
    std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
    return 2;
}
