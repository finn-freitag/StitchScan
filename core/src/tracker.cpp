// Lightweight frame-to-keyframe tracking for live capture guidance.
#include <opencv2/calib3d.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#include "stitchscan/stitchscan.hpp"

namespace stitchscan {

struct Tracker::Impl {
    cv::Ptr<cv::ORB> orb = cv::ORB::create(700, 1.2f, 6, 21, 0, 2, cv::ORB::FAST_SCORE, 21, 12);
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    cv::Size size;
    bool has = false;
};

Tracker::Tracker() : d(new Impl) {}
Tracker::~Tracker() { delete d; }
bool Tracker::hasKeyframe() const { return d->has; }

static cv::Mat wrap(const unsigned char* g, int w, int h, int stride) {
    return cv::Mat(h, w, CV_8U, const_cast<unsigned char*>(g), stride);
}

void Tracker::setKeyframe(const unsigned char* gray, int w, int h, int stride) {
    cv::Mat img = wrap(gray, w, h, stride);
    d->kps.clear();
    d->orb->detectAndCompute(img, cv::noArray(), d->kps, d->desc);
    d->size = img.size();
    d->has = d->kps.size() >= 20;
}

bool Tracker::track(const unsigned char* gray, int w, int h, int stride, TrackResult& out) {
    if (!d->has) return false;
    cv::Mat img = wrap(gray, w, h, stride);
    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    d->orb->detectAndCompute(img, cv::noArray(), kps, desc);
    if (kps.size() < 15 || desc.empty()) return false;
    cv::BFMatcher bf(cv::NORM_HAMMING);
    std::vector<std::vector<cv::DMatch>> m;
    bf.knnMatch(desc, d->desc, m, 2);
    std::vector<cv::Point2f> a, b;  // current, key
    for (auto& v : m)
        if (v.size() == 2 && v[0].distance < 0.8f * v[1].distance) {
            a.push_back(kps[v[0].queryIdx].pt);
            b.push_back(d->kps[v[0].trainIdx].pt);
        }
    if (a.size() < 12) return false;
    cv::Mat mask;
    cv::Mat H = cv::findHomography(a, b, cv::RANSAC, 3.0, mask, 500);
    if (H.empty()) return false;
    out.inliers = cv::countNonZero(mask);
    if (out.inliers < 12) return false;
    cv::Matx33d Hm(H);
    auto map = [&](double x, double y) {
        cv::Vec3d q = Hm * cv::Vec3d(x, y, 1);
        return cv::Point2f(float(q[0] / q[2]), float(q[1] / q[2]));
    };
    cv::Point2f c = map(w * 0.5, h * 0.5);
    out.dx = (c.x - d->size.width * 0.5) / d->size.width;
    out.dy = (c.y - d->size.height * 0.5) / d->size.height;
    std::vector<cv::Point2f> quad = {map(0, 0), map(w, 0), map(w, h), map(0, h)};
    double area = std::abs(cv::contourArea(quad));
    if (area <= 0) return false;
    out.scale = std::sqrt(double(w) * h / area);
    std::vector<cv::Point2f> key = {{0, 0},
                                    {(float)d->size.width, 0},
                                    {(float)d->size.width, (float)d->size.height},
                                    {0, (float)d->size.height}};
    if (!cv::isContourConvex(quad)) return false;
    std::vector<cv::Point2f> inter;
    float ia = cv::intersectConvexConvex(key, quad, inter);
    out.overlap = ia / (double(d->size.width) * d->size.height);
    return true;
}

double sharpness(const unsigned char* gray, int w, int h, int stride) {
    cv::Mat img = wrap(gray, w, h, stride), lap;
    cv::Laplacian(img, lap, CV_32F, 3);
    cv::Scalar mean, sd;
    cv::meanStdDev(lap, mean, sd);
    return sd[0] * sd[0];
}

}  // namespace stitchscan
