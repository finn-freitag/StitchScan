#include <opencv2/core.hpp>

#include <thread>

#include "model.hpp"

namespace stitchscan {

int resolveThreads(int t) {
    if (t > 0) return t;
    int n = (int)std::thread::hardware_concurrency();
    return n > 0 ? n : 4;
}

bool saveAlignment(const Alignment& a, const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::WRITE | cv::FileStorage::FORMAT_JSON);
    if (!fs.isOpened()) return false;
    fs << "format" << "stitchscan-alignment-1";
    fs << "groups" << "[";
    for (const auto& g : a.groups) {
        fs << "{" << "width" << g.width << "height" << g.height << "f" << g.K.f << "cx" << g.K.cx
           << "cy" << g.K.cy << "k1" << g.K.k1 << "k2" << g.K.k2 << "f0" << g.f0 << "vig1"
           << g.vig1 << "vig2" << g.vig2 << "}";
    }
    fs << "]";
    fs << "images" << "[";
    for (const auto& im : a.images) {
        fs << "{" << "path" << im.path << "width" << im.width << "height" << im.height << "group"
           << im.group << "used" << (int)im.used << "rvec" << cv::Mat(im.rvec) << "t"
           << cv::Mat(im.t) << "gainA" << cv::Mat(im.gainA) << "gainB" << cv::Mat(im.gainB)
           << "weight" << im.weight;
        if (!im.meshX.empty()) fs << "meshX" << im.meshX << "meshY" << im.meshY;
        if (!im.glare.empty()) fs << "glare" << im.glare;
        fs << "}";
    }
    fs << "]";
    if (a.height.valid())
        fs << "relief" << "{" << "ox" << a.height.origin.x << "oy" << a.height.origin.y << "cell"
           << a.height.cell << "Z" << a.height.Z << "}";
    const Layout& L = a.layout;
    fs << "layout" << "{" << "ox" << L.origin.x << "oy" << L.origin.y << "theta" << L.theta
       << "width" << L.width << "height" << L.height << "fox" << L.fullOrigin.x << "foy"
       << L.fullOrigin.y << "fullWidth" << L.fullWidth << "fullHeight" << L.fullHeight
       << "documentFound" << (int)L.documentFound << "nativePPU" << L.nativePPU << "metersPerUnit" << L.metersPerUnit << "}";
    const Illumination& I = a.illum;
    fs << "illum" << "{" << "valid" << (int)I.valid << "gx" << I.gridOrigin.x << "gy"
       << I.gridOrigin.y << "cell" << I.cell << "paper" << cv::Mat(I.paper) << "black"
       << I.blackLevel << "white" << I.whiteLevel;
    if (!I.logField.empty()) fs << "field" << I.logField;
    fs << "}";
    fs << "warnings" << "[";
    for (const auto& w : a.warnings) fs << w;
    fs << "]";
    return true;
}

template <int N>
static cv::Vec<double, N> readVec(const cv::FileNode& n) {
    cv::Mat m;
    n >> m;
    cv::Vec<double, N> v;
    for (int i = 0; i < N && i < (int)m.total(); ++i) v[i] = m.at<double>(i);
    return v;
}

bool loadAlignment(Alignment& a, const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened()) return false;
    if ((std::string)fs["format"] != "stitchscan-alignment-1") return false;
    a = Alignment();
    for (const auto& n : fs["groups"]) {
        CameraGroup g;
        g.width = (int)n["width"];
        g.height = (int)n["height"];
        g.K.f = (double)n["f"];
        g.K.cx = (double)n["cx"];
        g.K.cy = (double)n["cy"];
        g.K.k1 = (double)n["k1"];
        g.K.k2 = (double)n["k2"];
        g.f0 = (double)n["f0"];
        g.vig1 = (double)n["vig1"];
        g.vig2 = (double)n["vig2"];
        a.groups.push_back(g);
    }
    for (const auto& n : fs["images"]) {
        ImageModel im;
        im.path = (std::string)n["path"];
        im.width = (int)n["width"];
        im.height = (int)n["height"];
        im.group = (int)n["group"];
        im.used = (int)n["used"] != 0;
        im.rvec = readVec<3>(n["rvec"]);
        im.t = readVec<3>(n["t"]);
        im.gainA = readVec<3>(n["gainA"]);
        im.gainB = readVec<kGainTerms>(n["gainB"]);
        im.weight = (double)n["weight"];
        if (!n["meshX"].empty()) {
            n["meshX"] >> im.meshX;
            n["meshY"] >> im.meshY;
        }
        if (!n["glare"].empty()) n["glare"] >> im.glare;
        a.images.push_back(im);
    }
    cv::FileNode H = fs["relief"];
    if (!H.empty()) {
        a.height.origin = {(double)H["ox"], (double)H["oy"]};
        a.height.cell = (double)H["cell"];
        H["Z"] >> a.height.Z;
    }
    cv::FileNode L = fs["layout"];
    a.layout.origin = {(double)L["ox"], (double)L["oy"]};
    a.layout.theta = (double)L["theta"];
    a.layout.width = (double)L["width"];
    a.layout.height = (double)L["height"];
    a.layout.fullOrigin = {(double)L["fox"], (double)L["foy"]};
    a.layout.fullWidth = (double)L["fullWidth"];
    a.layout.fullHeight = (double)L["fullHeight"];
    a.layout.documentFound = (int)L["documentFound"] != 0;
    a.layout.nativePPU = (double)L["nativePPU"];
    if (!L["metersPerUnit"].empty()) a.layout.metersPerUnit = (double)L["metersPerUnit"];
    cv::FileNode I = fs["illum"];
    a.illum.valid = (int)I["valid"] != 0;
    a.illum.gridOrigin = {(double)I["gx"], (double)I["gy"]};
    a.illum.cell = (double)I["cell"];
    a.illum.paper = readVec<3>(I["paper"]);
    a.illum.blackLevel = (double)I["black"];
    a.illum.whiteLevel = (double)I["white"];
    if (!I["field"].empty()) I["field"] >> a.illum.logField;
    for (const auto& w : fs["warnings"]) a.warnings.push_back((std::string)w);
    return true;
}

}  // namespace stitchscan
