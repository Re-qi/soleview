#pragma once

#include <QString>
#include <QWidget>

class PanoGlobe;
class QLabel;
class QPushButton;

// 全景查看器窗口（独立进程）：只负责展示一张球面图并接受拖动 / 缩放 / 重置，
// 不读 SoleView 配置、不写任何文件；关闭即退出，主程序的原图与缩放不受影响。
//
// 单实例复用：同一个窗口可以被主程序反复投递新图（见 openImage）。换图成功才替换
// 当前画面；失败保留原图并把原因写回 panoError，避免一张坏图把已开的窗口清成黑屏。
class PanoWindow : public QWidget
{
    Q_OBJECT
public:
    explicit PanoWindow(const QString &imagePath, double heading, double pitch, double fov,
                        QWidget *parent = nullptr, float exposureEv = 0.0f);

    bool ok() const { return m_ok; }
    PanoGlobe *globe() const { return m_globe; }
    QString imagePath() const { return m_imagePath; }

    // 换图入口（首次加载与单实例复用共用）：成功后更新标题、按新图宽高比调整窗口
    // 尺寸并重置视角；失败时不动当前画面，返回 false，原因见 property("panoError")。
    bool openImage(const QString &imagePath, double heading, double pitch, double fov,
                   float exposureEv = 0.0f);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void buildUi();
    void placeHud();
    void syncHud();
    void syncWindowForImage(bool recenter);

private:
    PanoGlobe *m_globe = nullptr;
    QWidget *m_hud = nullptr;
    QPushButton *m_resetBtn = nullptr;
    QLabel *m_fovLabel = nullptr;
    QString m_imagePath;
    bool m_ok = false;
};
