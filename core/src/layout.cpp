// Output layout: straighten (document edges or dominant lines horizontal) and
// crop (detected document rectangle, otherwise largest well covered rectangle).
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

#include "photometric.hpp"

namespace stitchscan {

namespace {

struct RectCand {
    cv::RotatedRect rr;
    double score = 0;
};

// Largest axis aligned rectangle of ones in a binary mask (histogram method).
cv::Rect maxRect(const cv::Mat& mask) {
    std::vector<int> h(mask.cols, 0);
    cv::Rect best;
    long bestA = 0;
    for (int y = 0; y < mask.rows; ++y) {
        const uchar* m = mask.ptr<uchar>(y);
        for (int x = 0; x < mask.cols; ++x) h[x] = m[x] ? h[x] + 1 : 0;
        std::vector<int> st;
        for (int x = 0; x <= mask.cols; ++x) {
            int cur = x < mask.cols ? h[x] : 0;
            while (!st.empty() && h[st.back()] >= cur) {
                int height = h[st.back()];
                st.pop_back();
                int left = st.empty() ? 0 : st.back() + 1;
                long a = long(height) * (x - left);
                if (a > bestA) {
                    bestA = a;
                    best = cv::Rect(left, y - height + 1, x - left, height);
                }
            }
            st.push_back(x);
        }
    }
    return best;
}

double dominantAngle(const cv::Mat& gray, const cv::Mat& mask, double& confidence) {
    cv::Mat edges;
    cv::Canny(gray, edges, 40, 120);
    edges.setTo(0, ~mask);
    std::vector<cv::Vec4i> lines;
    int minLen = std::max(20, std::min(gray.cols, gray.rows) / 25);
    cv::HoughLinesP(edges, lines, 1, CV_PI / 720, 40, minLen, 3);
    const int B = 180;  // 0.5 degree bins over [-45, 45)
    std::vector<double> hist(B, 0);
    double total = 0;
    for (auto& l : lines) {
        double dx = l[2] - l[0], dy = l[3] - l[1];
        double len = std::hypot(dx, dy);
        double a = std::atan2(dy, dx) * 180 / CV_PI;
        while (a >= 45) a -= 90;
        while (a < -45) a += 90;
        int b = std::clamp(int((a + 45) * 2), 0, B - 1);
        hist[b] += len;
        total += len;
    }
    if (total <= 0) {
        confidence = 0;
        return 0;
    }
    int best = 0;
    double bestV = -1;
    for (int b = 0; b < B; ++b) {
        double v = hist[(b + B - 1) % B] + hist[b] + hist[(b + 1) % B];
        if (v > bestV) {
            bestV = v;
            best = b;
        }
    }
    // weighted mean around the peak
    double s = 0, ws = 0;
    for (int d = -2; d <= 2; ++d) {
        int b = (best + d + B) % B;
        double a = (best + d) * 0.5 - 45 + 0.25;
        s += hist[b] * a;
        ws += hist[b];
    }
    confidence = bestV / total;
    return ws > 0 ? s / ws : 0;
}

}  // namespace

void solveLayout(Alignment& A, const cv::Mat& preview8, const cv::Mat& cov,
                 const cv::Point2d& previewOrigin, double previewPPU, const AnalyzeOptions& opt) {
    Layout& L = A.layout;
    cv::Mat mask = cov > 0;
    // shrink coverage a little: borders of the mosaic are unreliable
    cv::erode(mask, mask, cv::getStructuringElement(cv::MORPH_RECT, {3, 3}));
    cv::Mat gray;
    cv::cvtColor(preview8, gray, cv::COLOR_BGR2GRAY);
    const double covArea = cv::countNonZero(mask);
    const int minDim = std::min(gray.cols, gray.rows);

    // ---- document rectangle candidates
    RectCand best;
    if (opt.autoCrop && covArea > 0) {
        std::vector<cv::Mat> bins;
        // (a) Otsu on brightness: paper vs darker background
        {
            cv::Mat g = gray.clone();
            g.setTo(0, ~mask);
            cv::Mat b;
            std::vector<uchar> v;
            for (int y = 0; y < g.rows; ++y)
                for (int x = 0; x < g.cols; ++x)
                    if (mask.at<uchar>(y, x)) v.push_back(g.at<uchar>(y, x));
            cv::Mat vm(v, false);
            double t = cv::threshold(vm, vm.clone(), 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);
            cv::threshold(g, b, t, 255, cv::THRESH_BINARY);
            bins.push_back(b);
        }
        // (b) edges, closed into regions
        {
            cv::Mat e;
            cv::Mat bl;
            cv::GaussianBlur(gray, bl, cv::Size(0, 0), 1.5);
            cv::Canny(bl, e, 30, 90);
            cv::dilate(e, e, cv::getStructuringElement(cv::MORPH_RECT, {3, 3}));
            cv::Mat filled = cv::Mat::zeros(e.size(), CV_8U);
            std::vector<std::vector<cv::Point>> cs;
            cv::findContours(e, cs, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
            for (size_t k = 0; k < cs.size(); ++k)
                cv::drawContours(filled, cs, (int)k, 255, cv::FILLED);
            bins.push_back(filled);
        }
        for (auto& b : bins) {
            int k = std::max(3, minDim / 60) | 1;
            cv::Mat se = cv::getStructuringElement(cv::MORPH_ELLIPSE, {k, k});
            cv::morphologyEx(b, b, cv::MORPH_CLOSE, se);
            cv::morphologyEx(b, b, cv::MORPH_OPEN, se);
            b &= mask;
            std::vector<std::vector<cv::Point>> cs;
            cv::findContours(b, cs, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
            for (auto& c : cs) {
                double area = cv::contourArea(c);
                if (area < 0.12 * covArea) continue;
                cv::RotatedRect rr = cv::minAreaRect(c);
                double ra = rr.size.area();
                if (ra <= 0) continue;
                double rect = area / ra;
                if (rect < 0.9) continue;
                // the rectangle must be inside the covered area
                cv::Mat rm = cv::Mat::zeros(mask.size(), CV_8U);
                cv::Point2f pts[4];
                rr.points(pts);
                std::vector<cv::Point> poly(pts, pts + 4);
                cv::fillConvexPoly(rm, poly, 255);
                double inside = cv::countNonZero(rm & mask) / std::max(1.0, (double)cv::countNonZero(rm));
                if (inside < 0.97) continue;
                // reject when the "document" is just the coverage itself (no
                // document border visible): its border must have contrast
                cv::Mat ring;
                cv::Mat inner = cv::Mat::zeros(mask.size(), CV_8U);
                cv::RotatedRect shrunk(rr.center, rr.size * 0.97f, rr.angle);
                shrunk.points(pts);
                std::vector<cv::Point> poly2(pts, pts + 4);
                cv::fillConvexPoly(inner, poly2, 255);
                cv::Mat outer = cv::Mat::zeros(mask.size(), CV_8U);
                cv::RotatedRect grown(rr.center, rr.size * 1.04f, rr.angle);
                grown.points(pts);
                std::vector<cv::Point> poly3(pts, pts + 4);
                cv::fillConvexPoly(outer, poly3, 255);
                cv::Mat outside = outer & ~rm & mask;
                cv::Mat inRing = rm & ~inner;
                if (cv::countNonZero(outside) < 0.15 * cv::countNonZero(outer & ~rm)) continue;
                double mIn = cv::mean(gray, inRing)[0], mOut = cv::mean(gray, outside)[0];
                if (std::abs(mIn - mOut) < 12) continue;
                // A document is lighter than the surface it lies on. A darker
                // rectangle on bright surroundings is a frame/map/photo *inside*
                // the document (typically when the sheet's border was not fully
                // photographed) and must not become the crop.
                if (mOut > mIn) continue;
                double score = area * rect;
                if (score > best.score) {
                    best.rr = rr;
                    best.score = score;
                }
            }
        }
    }

    double theta = 0;  // rotation of the output frame relative to the plane
    bool doc = best.score > 0;
    if (doc) {
        // minAreaRect angle convention varies; derive from the box edges
        cv::Point2f p[4];
        best.rr.points(p);
        double bestAng = 0, bestLen = 0;
        for (int k = 0; k < 4; ++k) {
            cv::Point2f d = p[(k + 1) % 4] - p[k];
            double len = std::hypot(d.x, d.y);
            double a = std::atan2(d.y, d.x);
            // fold into [-45, 45) degrees
            while (a >= CV_PI / 4) a -= CV_PI / 2;
            while (a < -CV_PI / 4) a += CV_PI / 2;
            if (len > bestLen) {
                bestLen = len;
                bestAng = a;
            }
        }
        theta = bestAng;
    } else if (opt.autoStraighten) {
        double conf;
        double a = dominantAngle(gray, mask, conf);
        if (conf > 0.2) theta = a * CV_PI / 180;
    }

    // rotate the preview by theta and find crop in rotated coordinates
    auto toRot = [&](const cv::Point2d& p) {  // preview px -> rotated frame (px units)
        double c = std::cos(theta), s = std::sin(theta);
        return cv::Point2d(c * p.x + s * p.y, -s * p.x + c * p.y);
    };
    // bounding box of coverage in rotated frame
    std::vector<cv::Point> nz;
    cv::findNonZero(mask, nz);
    if (nz.empty()) return;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (auto& q : nz) {
        cv::Point2d r = toRot(cv::Point2d(q.x, q.y));
        x0 = std::min(x0, r.x);
        y0 = std::min(y0, r.y);
        x1 = std::max(x1, r.x);
        y1 = std::max(y1, r.y);
    }
    // rotated mask
    cv::Mat rmask((int)std::ceil(y1 - y0) + 1, (int)std::ceil(x1 - x0) + 1, CV_8U, cv::Scalar(0));
    {
        double c = std::cos(theta), s = std::sin(theta);
        // rotated(x,y) = R(-theta) p - (x0,y0)  =>  p = R(theta) (r + (x0,y0))
        cv::Mat M = (cv::Mat_<double>(2, 3) << c, -s, c * x0 - s * y0, s, c, s * x0 + c * y0);
        cv::warpAffine(mask, rmask, M, rmask.size(), cv::INTER_NEAREST | cv::WARP_INVERSE_MAP);
    }

    auto setFrame = [&](double rx, double ry, double w, double h, cv::Point2d& origin,
                        double& W, double& H) {
        // rotated px (rx,ry) relative to (x0,y0) -> preview px -> plane
        double c = std::cos(theta), s = std::sin(theta);
        double ax = rx + x0, ay = ry + y0;
        cv::Point2d p(c * ax - s * ay, s * ax + c * ay);
        origin = previewOrigin + p / previewPPU;
        W = w / previewPPU;
        H = h / previewPPU;
    };
    setFrame(0, 0, rmask.cols, rmask.rows, L.fullOrigin, L.fullWidth, L.fullHeight);
    L.theta = theta;

    if (doc) {
        cv::Point2f p[4];
        best.rr.points(p);
        double rx0 = 1e300, ry0 = 1e300, rx1 = -1e300, ry1 = -1e300;
        for (auto& q : p) {
            cv::Point2d r = toRot(cv::Point2d(q.x, q.y));
            rx0 = std::min(rx0, r.x);
            ry0 = std::min(ry0, r.y);
            rx1 = std::max(rx1, r.x);
            ry1 = std::max(ry1, r.y);
        }
        // inset slightly to drop the document edge itself
        double ins = 0.003 * std::max(rx1 - rx0, ry1 - ry0) + 1.0;
        setFrame(rx0 - x0 + ins, ry0 - y0 + ins, rx1 - rx0 - 2 * ins, ry1 - ry0 - 2 * ins,
                 L.origin, L.width, L.height);
        L.documentFound = true;
    } else {
        cv::Rect r = maxRect(rmask);
        double area = cv::countNonZero(rmask);
        if (opt.autoCrop && r.area() >= 0.8 * area) {
            setFrame(r.x + 1, r.y + 1, r.width - 2, r.height - 2, L.origin, L.width, L.height);
        } else {
            L.origin = L.fullOrigin;
            L.width = L.fullWidth;
            L.height = L.fullHeight;
        }
        L.documentFound = false;
    }
}

}  // namespace stitchscan
