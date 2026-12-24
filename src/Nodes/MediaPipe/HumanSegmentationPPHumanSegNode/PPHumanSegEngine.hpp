#pragma once

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <string>
#include <utility>
#include <vector>

namespace PPHumanSeg
{

inline void applyDnnBackend(cv::dnn::Net& net, bool preferCuda, bool& usingCuda)
{
    if (preferCuda) {
        net.setPreferableBackend(cv::dnn::DNN_BACKEND_CUDA);
        net.setPreferableTarget(cv::dnn::DNN_TARGET_CUDA);
        usingCuda = true;
        return;
    }
    net.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
    net.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
    usingCuda = false;
}

inline void fallbackDnnNetToCpu(cv::dnn::Net& net, bool& usingCuda)
{
    if (!usingCuda) {
        return;
    }
    usingCuda = false;
    net.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
    net.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
}

inline void dnnForward(cv::dnn::Net& net,
                       bool& usingCuda,
                       const cv::Mat& inputBlob,
                       std::vector<cv::Mat>& outputs)
{
    const std::vector<cv::String> outNames = net.getUnconnectedOutLayersNames();
    try {
        net.setInput(inputBlob);
        net.forward(outputs, outNames);
    } catch (const cv::Exception&) {
        if (!usingCuda) {
            throw;
        }
        fallbackDnnNetToCpu(net, usingCuda);
        net.setInput(inputBlob);
        net.forward(outputs, outNames);
    }
}

/** 将单通道 0/255 alpha 写入 BGRA Mat 的 A 通道（其余通道不动） */
inline void replaceAlphaChannel(cv::Mat& bgra, const cv::Mat& alpha255)
{
    CV_Assert(bgra.type() == CV_8UC4 && alpha255.type() == CV_8UC1);
    const int fromTo[] = {0, 3};
    std::vector<cv::Mat> src{alpha255};
    std::vector<cv::Mat> dst{bgra};
    cv::mixChannels(src, dst, fromTo, 1);
}

struct SegmentationResult
{
    /// 前景：CV_8UC4 BGRA，人像区 alpha=255，其余 (0,0,0,0) 透明黑
    cv::Mat foreground;
    /// 背景：CV_8UC4 BGRA，非人像区 alpha=255，人像区 (0,0,0,0) 透明黑
    cv::Mat background;
    cv::Mat mask;
    bool valid = false;
};

class PPHumanSegModel
{
public:
    explicit PPHumanSegModel(const std::string& modelPath, bool preferCuda = true)
        : modelPath_(modelPath)
        , inputSize_(192, 192)
        , preferCuda_(preferCuda)
    {
        net_ = cv::dnn::readNet(modelPath_);
        applyDnnBackend(net_, preferCuda_, usingCuda_);
    }

    bool isLoaded() const { return !net_.empty(); }
    bool usingCuda() const { return usingCuda_; }
    void disableCuda() { fallbackDnnNetToCpu(net_, usingCuda_); }

    cv::Mat inferMask(const cv::Mat& srcImage)
    {
        if (srcImage.empty() || !isLoaded()) {
            return {};
        }

        cv::Mat inputBlob;
        preprocess(srcImage, inputBlob);

        std::vector<cv::Mat> outputs;
        dnnForward(net_, usingCuda_, inputBlob, outputs);
        return postprocessMask(outputs, cv::Size(srcImage.cols, srcImage.rows));
    }

    /**
     * @brief 按 mask 拆分前景/背景，输出 BGRA 带 alpha（黑底改透明）
     *
     * - 前景：人像区保留原 RGB 且 alpha=255；其余区域 RGB 置黑、alpha=0
     *   （透明黑：启用混合的下游（Canvas3DGl/ImageConst/ROI）呈现透明；
     *   禁用混合的直绘下游按 RGB 显示仍为黑色，与旧行为一致）
     * - 背景：对称处理（非人像区保留）
     * - 下游 OpenCV 消费经 resolveBgrMatFromFrame/ensureBgr 自动转 BGR，不受影响
     */
    static SegmentationResult splitForegroundBackground(const cv::Mat& srcImage, const cv::Mat& mask)
    {
        SegmentationResult result;
        if (srcImage.empty() || mask.empty()) {
            return result;
        }

        // 统一为 BGR（历史调用方传 BGR；防 4ch/灰度直入）
        cv::Mat bgr;
        if (srcImage.channels() == 4) {
            cv::cvtColor(srcImage, bgr, cv::COLOR_BGRA2BGR);
        } else if (srcImage.channels() == 3) {
            bgr = srcImage;
        } else {
            cv::cvtColor(srcImage, bgr, cv::COLOR_GRAY2BGR);
        }

        cv::Mat personMask;
        cv::compare(mask, 1, personMask, cv::CMP_EQ);   // 0/1

        cv::Mat personAlpha;
        cv::compare(personMask, 0, personAlpha, cv::CMP_GT);  // 0/255
        cv::Mat bgMask;
        cv::bitwise_not(personMask, bgMask);
        cv::Mat bgAlpha;
        cv::bitwise_not(personAlpha, bgAlpha);

        // 前景：mask 外像素被 copyTo 置黑，再写 alpha 通道成透明黑
        cv::Mat fgBgr;
        bgr.copyTo(fgBgr, personMask);
        cv::cvtColor(fgBgr, result.foreground, cv::COLOR_BGR2BGRA);
        replaceAlphaChannel(result.foreground, personAlpha);

        cv::Mat bgBgr;
        bgr.copyTo(bgBgr, bgMask);
        cv::cvtColor(bgBgr, result.background, cv::COLOR_BGR2BGRA);
        replaceAlphaChannel(result.background, bgAlpha);

        result.mask = std::move(personMask);
        result.valid = true;
        return result;
    }

    SegmentationResult infer(const cv::Mat& srcImage)
    {
        const cv::Mat mask = inferMask(srcImage);
        return splitForegroundBackground(srcImage, mask);
    }

private:
    void preprocess(const cv::Mat& img, cv::Mat& blob)
    {
        cv::Mat rgb;
        cv::cvtColor(img, rgb, cv::COLOR_BGR2RGB);
        cv::Mat resized;
        cv::resize(rgb, resized, inputSize_, 0, 0, cv::INTER_LINEAR);
        resized.convertTo(resized, CV_32F, 1.0 / 255.0);
        resized -= cv::Scalar(0.5, 0.5, 0.5);
        resized /= cv::Scalar(0.5, 0.5, 0.5);
        blob = cv::dnn::blobFromImage(resized);
    }

    static cv::Mat postprocessMask(const std::vector<cv::Mat>& outputs, const cv::Size& orgSize)
    {
        if (outputs.empty() || outputs[0].dims != 4) {
            return {};
        }

        const cv::Mat& output = outputs[0];
        const int numClasses = output.size[1];
        const int height = output.size[2];
        const int width = output.size[3];
        if (numClasses < 2 || height <= 0 || width <= 0) {
            return {};
        }

        const float* basePtr = output.ptr<float>();
        const int planeSize = height * width;
        std::vector<cv::Mat> resizedChannels(static_cast<size_t>(numClasses));
        for (int c = 0; c < numClasses; ++c) {
            cv::Mat channel(height, width, CV_32F, const_cast<float*>(basePtr + c * planeSize));
            cv::resize(channel, resizedChannels[static_cast<size_t>(c)], orgSize, 0, 0, cv::INTER_LINEAR);
        }

        cv::Mat mask(orgSize, CV_8UC1);
        for (int y = 0; y < orgSize.height; ++y) {
            auto* row = mask.ptr<uchar>(y);
            for (int x = 0; x < orgSize.width; ++x) {
                int bestClass = 0;
                float bestScore = resizedChannels[0].at<float>(y, x);
                for (int c = 1; c < numClasses; ++c) {
                    const float score = resizedChannels[static_cast<size_t>(c)].at<float>(y, x);
                    if (score > bestScore) {
                        bestScore = score;
                        bestClass = c;
                    }
                }
                row[x] = static_cast<uchar>(bestClass);
            }
        }
        return mask;
    }

    std::string modelPath_;
    cv::dnn::Net net_;
    cv::Size inputSize_;
    bool preferCuda_ = true;
    bool usingCuda_ = false;
};

} // namespace PPHumanSeg
