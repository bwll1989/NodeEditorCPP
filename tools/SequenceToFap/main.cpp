#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <QApplication>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QImage>
#include <QIcon>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrent/QtConcurrentRun>

#include "fap/FapWriter.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
}

namespace fs = std::filesystem;

static std::string utf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

static QString convertSequence(const QString& inputDir, double fps,
                               const QString& outputFile,
                               const std::function<void(int)>& progress) {
    try {
        const fs::path dir(inputDir.toStdWString());
        const fs::path output(outputFile.toStdWString());
        if (!fs::is_directory(dir)) return QStringLiteral("序列帧目录不存在或不可访问。");

        std::vector<fs::path> images;
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (!entry.is_regular_file()) continue;
            auto ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return char(std::tolower(c)); });
            if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" ||
                ext == ".tif" || ext == ".tiff" || ext == ".webp") images.push_back(entry.path());
        }
        std::sort(images.begin(), images.end(), [](const fs::path& a, const fs::path& b) {
            return a.filename().native() < b.filename().native();
        });
        if (images.empty()) return QStringLiteral("所选目录中没有支持的图片（PNG/JPG/BMP/TIFF/WebP）。");

        if (images.size() > UINT32_MAX) return QStringLiteral("帧数超过 FAP 格式上限。");
        QImage probe(QString::fromStdWString(images.front().wstring()));
        if (probe.isNull()) return QStringLiteral("无法解码首帧图片。");
        const int width = probe.width(), height = probe.height();
        const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_HAP);
        if (!codec) return QStringLiteral("FFmpeg 库中没有 HAP 编码器。");
        AVCodecContext* enc = avcodec_alloc_context3(codec);
        if (!enc) return QStringLiteral("无法创建 HAP 编码器。");
        struct EncGuard { AVCodecContext* p; ~EncGuard(){ avcodec_free_context(&p); } } encGuard{enc};
        const AVRational rate = av_d2q(fps, 100000);
        enc->width = width; enc->height = height; enc->pix_fmt = AV_PIX_FMT_RGBA;
        enc->time_base = AVRational{rate.den, rate.num}; enc->framerate = rate;
        // HAP 支持 slice/chunk 并行。块数限制在 1..8，避免小帧过度拆分。
        const unsigned int cores = std::thread::hardware_concurrency();
        const int chunks = static_cast<int>(std::clamp(cores ? cores : 4u, 1u, 8u));
        enc->thread_count = chunks;
        enc->thread_type = FF_THREAD_SLICE;
        av_opt_set_int(enc->priv_data, "chunks", chunks, 0);
        // 体积优先：固定启用 Snappy 二次压缩。
        av_opt_set(enc->priv_data, "compressor", "snappy", 0);
        if (av_opt_set(enc->priv_data, "format", "hap_alpha", 0) < 0 || avcodec_open2(enc, codec, nullptr) < 0)
            return QStringLiteral("Hap5/DXT5 编码器初始化失败。");
        fap::Header hdr;
        hdr.codec_variant = fap::kVariantHap5; hdr.width = width; hdr.height = height;
        hdr.fps_num = rate.num; hdr.fps_den = rate.den;
        std::random_device rng; hdr.xor_seed = (static_cast<std::uint64_t>(rng()) << 32) | rng();
        fap::Writer writer;
        if (fap::Writer::create(utf8(fs::absolute(output)), hdr, writer) != fap::Err::Ok)
            return QStringLiteral("无法创建输出 FAP 文件。");
        AVFrame* frame = av_frame_alloc(); AVPacket* packet = av_packet_alloc();
        if (!frame || !packet) { av_frame_free(&frame); av_packet_free(&packet); return QStringLiteral("内存不足。"); }
        struct BufGuard { AVFrame* f; AVPacket* p; ~BufGuard(){ av_frame_free(&f); av_packet_free(&p); } } bufGuard{frame, packet};
        frame->format = enc->pix_fmt; frame->width = width; frame->height = height;
        if (av_frame_get_buffer(frame, 32) < 0) return QStringLiteral("编码帧缓冲区分配失败。");
        auto drain = [&]() {
            for (;;) {
                const int ret = avcodec_receive_packet(enc, packet);
                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return true;
                if (ret < 0) return false;
                const auto pts = av_rescale_q(packet->pts, enc->time_base, AVRational{1, 1000000});
                const auto err = writer.writeFrame(pts, packet->data, static_cast<std::size_t>(packet->size));
                av_packet_unref(packet);
                if (err != fap::Err::Ok) return false;
            }
        };
        for (std::size_t i = 0; i < images.size(); ++i) {
            QImage image(QString::fromStdWString(images[i].wstring()));
            if (image.isNull()) return QStringLiteral("图片读取失败：%1").arg(QString::fromStdWString(images[i].filename().wstring()));
            if (image.width() != width || image.height() != height)
                return QStringLiteral("序列帧尺寸不一致：%1").arg(QString::fromStdWString(images[i].filename().wstring()));
            image = image.convertToFormat(QImage::Format_RGBA8888);
            if (av_frame_make_writable(frame) < 0) return QStringLiteral("编码帧缓冲区不可写。");
            for (int y = 0; y < height; ++y)
                std::memcpy(frame->data[0] + y * frame->linesize[0], image.constScanLine(y), static_cast<std::size_t>(width) * 4);
            frame->pts = static_cast<std::int64_t>(i);
            if (avcodec_send_frame(enc, frame) < 0 || !drain()) return QStringLiteral("Hap5 编码或 FAP 写入失败。");
            progress(static_cast<int>((i + 1) * 100 / images.size()));
        }
        if (avcodec_send_frame(enc, nullptr) < 0 || !drain()) return QStringLiteral("编码收尾失败。");
        if (writer.finish() != fap::Err::Ok) return QStringLiteral("FAP 文件收尾失败。");
        return {};
    } catch (const std::exception& e) {
        return QStringLiteral("转换失败：%1").arg(QString::fromUtf8(e.what()));
    }
}

class SequenceToFapWindow final : public QWidget {
public:
    SequenceToFapWindow() {
        setWindowTitle(QStringLiteral("序列帧转 FAP"));
        setWindowIcon(QIcon(QStringLiteral(":/icons/icon.svg")));
        setMinimumWidth(560);
        auto* layout = new QVBoxLayout(this);
        auto* form = new QFormLayout;
        auto* sequenceRow = new QHBoxLayout;
        sequenceDir_ = new QLineEdit;
        auto* chooseSequence = new QPushButton(QStringLiteral("浏览…"));
        sequenceRow->addWidget(sequenceDir_);
        sequenceRow->addWidget(chooseSequence);
        form->addRow(QStringLiteral("序列帧目录："), sequenceRow);

        fps_ = new QDoubleSpinBox;
        fps_->setRange(0.01, 240.0);
        fps_->setDecimals(3);
        fps_->setValue(25.0);
        fps_->setSuffix(QStringLiteral(" fps"));
        form->addRow(QStringLiteral("帧率："), fps_);

        auto* outputRow = new QHBoxLayout;
        outputDir_ = new QLineEdit(QFileInfo(QApplication::applicationFilePath()).absolutePath());
        auto* chooseOutput = new QPushButton(QStringLiteral("浏览…"));
        outputRow->addWidget(outputDir_);
        outputRow->addWidget(chooseOutput);
        form->addRow(QStringLiteral("输出目录："), outputRow);

        outputName_ = new QLineEdit(QStringLiteral("output.fap"));
        form->addRow(QStringLiteral("输出文件名："), outputName_);
        layout->addLayout(form);

        status_ = new QLabel(QStringLiteral("支持 PNG、JPG、BMP、TIFF 和 WebP；帧按文件名排序。"));
        status_->setWordWrap(true);
        layout->addWidget(status_);
        progress_ = new QProgressBar;
        progress_->setRange(0, 100);
        progress_->setValue(0);
        layout->addWidget(progress_);
        convert_ = new QPushButton(QStringLiteral("开始转换"));
        layout->addWidget(convert_);

        connect(chooseSequence, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择序列帧目录"), sequenceDir_->text());
            if (!path.isEmpty()) sequenceDir_->setText(path);
        });
        connect(chooseOutput, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择输出目录"), outputDir_->text());
            if (!path.isEmpty()) outputDir_->setText(path);
        });
        connect(convert_, &QPushButton::clicked, this, [this] { startConversion(); });

        watcher_ = new QFutureWatcher<QString>(this);
        connect(watcher_, &QFutureWatcher<QString>::finished, this, [this] {
            const QString error = watcher_->result();
            convert_->setEnabled(true);
            status_->setText(error.isEmpty() ? QStringLiteral("转换完成。") : error);
            if (error.isEmpty()) QMessageBox::information(this, QStringLiteral("完成"), QStringLiteral("FAP 文件已生成。"));
            else QMessageBox::critical(this, QStringLiteral("转换失败"), error);
        });
    }

private:
    void startConversion() {
        const QString dir = sequenceDir_->text().trimmed();
        const QString outputDir = outputDir_->text().trimmed();
        QString filename = outputName_->text().trimmed();
        if (dir.isEmpty() || outputDir.isEmpty() || filename.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("信息不完整"), QStringLiteral("请选择序列帧目录、输出目录并填写文件名。"));
            return;
        }
        if (QFileInfo(filename).suffix().compare(QStringLiteral("fap"), Qt::CaseInsensitive) != 0)
            filename += QStringLiteral(".fap");
        const QString output = QDir(outputDir).filePath(filename);
        if (!QDir(outputDir).exists()) {
            QMessageBox::warning(this, QStringLiteral("输出目录无效"), QStringLiteral("输出目录不存在。"));
            return;
        }
        const double fps = fps_->value();
        convert_->setEnabled(false);
        progress_->setValue(0);
        status_->setText(QStringLiteral("正在编码，请稍候…"));
        watcher_->setFuture(QtConcurrent::run([this, dir, fps, output] {
            return convertSequence(dir, fps, output, [this](int value) {
                QMetaObject::invokeMethod(this, [this, value] { progress_->setValue(value); }, Qt::QueuedConnection);
            });
        }));
    }

    QLineEdit* sequenceDir_ = nullptr;
    QDoubleSpinBox* fps_ = nullptr;
    QLineEdit* outputDir_ = nullptr;
    QLineEdit* outputName_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* convert_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QFutureWatcher<QString>* watcher_ = nullptr;
};

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/icon.svg")));
    SequenceToFapWindow window;
    window.show();
    return app.exec();
}
