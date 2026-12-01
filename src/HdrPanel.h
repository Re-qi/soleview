#pragma once

#include <QWidget>

class QSlider;
class QPushButton;
class QTimer;

// 顶栏 HDR 浮层（需求池 H1-8 / Issue #4）：三档显示模式 + 曝光 EV。
//
// 三档只决定「请求什么输出」，不是三种画面算法：本版没有原生 HDR 输出路径
// （Qt6 Windows 后端只出 8bit SDR），所以三种模式最终都走 I3-2 的 SDR 预览，
// 面板底部一行把「选了什么 / 实际生效什么 / 为什么」写清楚。
//
// 交互与视觉按 2026-11-29 通过的低保真稿落地：
//   标题「显示模式」+ 三段式分段控件（自动检测｜开启｜关闭，中性高亮）；
//   曝光区独立一行：标签 + 当前 EV（一位小数）+ 小重置图标；
//   滑条保留 0 刻度，下方 -3 / 0 / +3 标尺；双击滑条或点重置图标归零。
// 沿用现有浮层习惯：Qt::Popup（点外面自动关）、Esc 关闭、尺寸固定不挤压画布。
class HdrPanel : public QWidget
{
    Q_OBJECT
public:
    explicit HdrPanel(QWidget *parent = nullptr);

    // mode：0 自动检测 / 1 开启 / 2 关闭。hdrImage：当前图是否 HDR/EXR（决定滑块可用）。
    void setState(int mode, double ev, bool hdrImage);
    int mode() const { return m_mode; }
    double ev() const { return m_ev; }
    // 段位命中区（控件坐标）：冒烟探针按它发真实点击，不靠硬编码像素。
    QRect segmentGeometry(int index) const;
    // 曝光滑条（探针发双击用）。
    QSlider *exposureSlider() const { return m_slider; }

signals:
    void modePicked(int mode);
    void evPicked(double ev);
    // 面板收起（Esc / 点外面 / 再点顶栏）：宿主据此把焦点还给画布。
    void closed();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QRect segmentRect(int index) const;
    int segmentAt(const QPoint &pos) const;
    QString statusText() const;
    void resetExposure();
    void syncControlStyle();

    QPushButton *m_resetButton = nullptr;
    QSlider *m_slider = nullptr;
    QTimer *m_stateTimer = nullptr;

    int m_mode = 0;
    double m_ev = 0.0;
    bool m_hdrImage = false;
    int m_hoverSegment = -1;
};
