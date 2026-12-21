#ifndef GUI_MAINVIEWSETTING
#define GUI_MAINVIEWSETTING

#include <QColor>

namespace gui {

struct OnionSkinSettings {
    static constexpr int kMaxFramesPerSide = 6;

    OnionSkinSettings():
        enabled(false),
        previousFrameCount(1),
        nextFrameCount(1),
        previousTint(Qt::red),
        nextTint(Qt::blue),
        initialOpacity(0.30f),
        opacityFalloff(0.05f) {}

    bool enabled;
    int previousFrameCount;
    int nextFrameCount;
    QColor previousTint;
    QColor nextTint;
    float initialOpacity;
    float opacityFalloff;

    float opacityForDistance(int aDistance) const {
        return qBound(0.0f, initialOpacity - (aDistance - 1) * opacityFalloff, 1.0f);
    }
};

class MainViewSetting {
public:
    MainViewSetting():
        showLayerMesh(),
        cutImagesByTheFrame(),
        rotateViewACW(),
        resetRotateView(),
        rotateViewCW(),
        onionSkin() {}

    bool showLayerMesh;
    bool cutImagesByTheFrame;
    bool rotateViewACW;
    bool resetRotateView;
    bool rotateViewCW;
    OnionSkinSettings onionSkin;
};

} // namespace gui

#endif // GUI_MAINVIEWSETTING
