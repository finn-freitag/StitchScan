// Tile pyramid pack for fast deep zoom viewing (see include/stitchscan/stitchscan.hpp).
//
// File layout (little endian):
//   char[4]  "SSTP"
//   u32      version (1)
//   u32      width, height       full resolution size
//   u32      tileSize            e.g. 512
//   u32      levels              level k is the image downscaled by 2^k
//   per level: u32 width, height, cols, rows
//   per tile (level major, then row major): u64 offset, u32 length   (JPEG bytes)
//   tile data
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

#include "model.hpp"

namespace stitchscan {

namespace {
void putU32(std::vector<uchar>& b, uint32_t v) {
    for (int k = 0; k < 4; ++k) b.push_back(uchar(v >> (8 * k)));
}
void putU64(std::vector<uchar>& b, uint64_t v) {
    for (int k = 0; k < 8; ++k) b.push_back(uchar(v >> (8 * k)));
}
}  // namespace

bool writeTilePyramid(const cv::Mat& img, const std::string& path, int tileSize, int quality,
                      int threads, std::string& err) {
    if (img.empty() || img.type() != CV_8UC3) {
        err = "tiles: invalid image";
        return false;
    }
    const int T = std::max(64, tileSize);
    struct Level {
        cv::Mat m;
        int cols, rows;
    };
    std::vector<Level> lv;
    lv.push_back({img, (img.cols + T - 1) / T, (img.rows + T - 1) / T});
    while (std::max(lv.back().m.cols, lv.back().m.rows) > T / 2) {
        const cv::Mat& p = lv.back().m;
        cv::Mat h;
        cv::resize(p, h, cv::Size((p.cols + 1) / 2, (p.rows + 1) / 2), 0, 0, cv::INTER_AREA);
        lv.push_back({h, (h.cols + T - 1) / T, (h.rows + T - 1) / T});
    }
    struct Job {
        int level;
        cv::Rect r;
    };
    std::vector<Job> jobs;
    for (int l = 0; l < (int)lv.size(); ++l)
        for (int y = 0; y < lv[l].rows; ++y)
            for (int x = 0; x < lv[l].cols; ++x)
                jobs.push_back({l, cv::Rect(x * T, y * T, std::min(T, lv[l].m.cols - x * T),
                                            std::min(T, lv[l].m.rows - y * T))});
    std::vector<std::vector<uchar>> data(jobs.size());
    cv::parallel_for_(
        cv::Range(0, (int)jobs.size()),
        [&](const cv::Range& rg) {
            for (int k = rg.start; k < rg.end; ++k)
                cv::imencode(".jpg", lv[jobs[k].level].m(jobs[k].r), data[k],
                             {cv::IMWRITE_JPEG_QUALITY, quality});
        },
        resolveThreads(threads));

    std::vector<uchar> hdr;
    hdr.insert(hdr.end(), {'S', 'S', 'T', 'P'});
    putU32(hdr, 1);
    putU32(hdr, (uint32_t)img.cols);
    putU32(hdr, (uint32_t)img.rows);
    putU32(hdr, (uint32_t)T);
    putU32(hdr, (uint32_t)lv.size());
    for (auto& l : lv) {
        putU32(hdr, (uint32_t)l.m.cols);
        putU32(hdr, (uint32_t)l.m.rows);
        putU32(hdr, (uint32_t)l.cols);
        putU32(hdr, (uint32_t)l.rows);
    }
    uint64_t off = hdr.size() + jobs.size() * 12;
    for (auto& d : data) {
        putU64(hdr, off);
        putU32(hdr, (uint32_t)d.size());
        off += d.size();
    }
    std::string tmp = path + ".part";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        err = "cannot write " + path;
        return false;
    }
    bool ok = std::fwrite(hdr.data(), 1, hdr.size(), f) == hdr.size();
    for (auto& d : data) ok = ok && std::fwrite(d.data(), 1, d.size(), f) == d.size();
    ok = (std::fclose(f) == 0) && ok;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        err = "cannot write " + path;
        return false;
    }
    return true;
}

bool makeTilePyramid(const std::string& imagePath, const std::string& tilesPath, std::string& err) {
    cv::Mat img = cv::imread(imagePath, cv::IMREAD_COLOR);
    if (img.empty()) {
        err = "cannot read " + imagePath;
        return false;
    }
    return writeTilePyramid(img, tilesPath, 512, 85, 0, err);
}

}  // namespace stitchscan
