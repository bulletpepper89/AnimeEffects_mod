#include <functional>
#include <array>
#include <QMouseEvent>
#include <QOpenGLFunctions>
#include <QGuiApplication>
#include "XC.h"
#include "util/Finally.h"
#include "gl/Util.h"
#include "gl/Framebuffer.h"
#include "gl/Texture.h"
#include "core/ClippingFrame.h"
#include "gui/MainDisplayWidget.h"
#include "gui/ProjectHook.h"
#include "gui/ViaPoint.h"
#include "gui/ProjectTabBar.h"
#include "gui/KeyCommandMap.h"
#include "gui/MouseSetting.h"

namespace gui {

//-------------------------------------------------------------------------------------------------
MainDisplayWidget::MainDisplayWidget(ViaPoint& aViaPoint, QWidget* aParent):
    QOpenGLWidget(aParent),
    mViaPoint(aViaPoint),
    mGLDeviceInfo(),
    mProject(),
    mGLRoot(),
    mGLContextAccessor(this),
    mDefaultVAO(),
    mFramebuffer(),
    mOnionFramebuffer(),
    mOnionSkinShader(),
    mClippingFrame(),
    mDestinationTexturizer(),
    mTextureDrawer(),
    mPainterHandle(),
    mRenderingLock(),
    mRenderInfo(),
    mAbstractCursor(),
    mDriver(),
    mProjectTabBar(),
    mUsingTablet(false),
    mViewSetting(),
    mCanvasMover(),
    mMovingCanvasByTool(false),
    mMovingCanvasByKey(false),
    mMovingCanvasByMiddleMouseButton(false),
    mIsAdjustingBrushRadius(false),
    mIsSuppressingBrushStroke(false),
    mBrushRadiusDragRemainder(0),
    mDevicePixelRatio(1.0) {
    this->setObjectName(QStringLiteral("MainDisplayWidget"));
    this->setMouseTracking(true);
    this->setAutoFillBackground(false); // avoid autofill on QPainter::begin()

    // key binding
    if (mViaPoint.keyCommandMap()) {
        // move canvas
        {
            auto key = mViaPoint.keyCommandMap()->get("MoveCanvas");
            if (key) {
                key->invoker = [=]() {
                    mAbstractCursor.suspendEvent([=]() { updateCursor(); });
                    mMovingCanvasByKey = true;
                    mCanvasMover.setDragAndMove(mMovingCanvasByKey || mMovingCanvasByTool);
                };
                key->releaser = [=]() {
                    mMovingCanvasByKey = false;
                    mCanvasMover.setDragAndMove(mMovingCanvasByKey || mMovingCanvasByTool);
                    mAbstractCursor.resumeEvent();
                };
            }
        }

        // rotate canvas
        {
            auto key = mViaPoint.keyCommandMap()->get("RotateCanvas");
            if (key) {
                key->invoker = [=]() {
                    mAbstractCursor.suspendEvent([=]() { updateCursor(); });
                    mCanvasMover.setDragAndRotate(true);
                };
                key->releaser = [=]() {
                    mCanvasMover.setDragAndRotate(false);
                    mAbstractCursor.resumeEvent();
                };
            }
        }

        // rotate canvas clockwise
        {
            auto key = mViaPoint.keyCommandMap()->get("RotateCanvas15Clockwise");
            if (key) {

                key->invoker = [=]() {
                    mCanvasMover.rotate(qDegreesToRadians(15.0f));
                    updateRender();
                };
            }
        }

        // rotate canvas anti-clockwise
        {
            auto key = mViaPoint.keyCommandMap()->get("RotateCanvas15AntiClockwise");
            if (key) {

                key->invoker = [=]() {
                    mCanvasMover.rotate(qDegreesToRadians(-15.0f));
                    updateRender();
                };
            }
        }

        // reset canvas angle
        {
            auto key = mViaPoint.keyCommandMap()->get("ResetCanvasAngle");
            if (key) {
                key->invoker = [=]() {
                    mViaPoint.mainViewSetting().resetRotateView = true;
                    onViewSettingChanged(mViaPoint.mainViewSetting());
                    mViaPoint.mainViewSetting().resetRotateView = false;
                };
            }
        }
    }
}

MainDisplayWidget::~MainDisplayWidget() {
    mPainterHandle.reset();
    mTextureDrawer.reset();
    mOnionSkinShader.reset();
    mDestinationTexturizer.reset();
    mClippingFrame.reset();
    mOnionFramebuffer.reset();
    mFramebuffer.reset();
    mDefaultVAO.reset();

    gl::DeviceInfo::setInstance(nullptr);
    gl::Global::clearFunctions();
}

void MainDisplayWidget::setProject(core::Project* aProject) {
    mProject.reset();

    mRenderInfo = nullptr;
    mAbstractCursor = core::AbstractCursor();

    if (aProject) {
        mProject = aProject->pointee();
        mRenderInfo = &(static_cast<ProjectHook*>(mProject->hook())->renderInfo());
        mRenderInfo->camera.setDevicePixelRatio(this->devicePixelRatioF());
        mRenderInfo->camera.setScreenSize(this->size());
        mRenderInfo->camera.setImageSize(mProject->attribute().imageSize());
        mCanvasMover.setCamera(&(mRenderInfo->camera));
    }

    updateRender();
}

void MainDisplayWidget::setDriver(ctrl::Driver* aDriver) { mDriver = aDriver; }

void MainDisplayWidget::resetCamera() {
    if (mRenderInfo) {
        auto& camera = mRenderInfo->camera;
        auto scrSize = this->size();
        auto imgSize = camera.imageSize();
        camera.setCenter(QVector2D(scrSize.width() * 0.5f, scrSize.height() * 0.5f));
        if (scrSize.width() > 0 && scrSize.height() > 0 && imgSize.width() > 0 && imgSize.height() > 0) {
            auto scaleX = (float)scrSize.width() / imgSize.width();
            auto scaleY = (float)scrSize.height() / imgSize.height();
            auto minScale = scaleX < scaleY ? scaleX : scaleY;
            camera.setScale(minScale);
        }

        mCanvasMover.setCamera(&camera);
    }
}

void MainDisplayWidget::setProjectTabBar(ProjectTabBar* aTabBar) { mProjectTabBar = aTabBar; }

void MainDisplayWidget::updateRender() { this->update(); }

void MainDisplayWidget::initializeGL() {
    if (!this->context()->isValid()) {
        XC_FATAL_ERROR("OpenGL Error", "Invalid opengl context.", "");
    }
    // check version
    {
        auto version = this->format().version();
        if (version < gl::Global::kVersion) {
            auto obtainedVersion = QString::number(version.first) + "." + QString::number(version.second);
            auto requiredVersion =
                QString::number(gl::Global::kVersion.first) + "." + QString::number(gl::Global::kVersion.second);
            XC_FATAL_ERROR(
                "OpenGL Error",
                QString("Failed to get the correct OpenGL version.\n"
                        "The obtained version is %1,\n"
                        "but the required version is %2.")
                    .arg(obtainedVersion)
                    .arg(requiredVersion),
                ""
            );
        }
    }
    // initialize opengl functions
    auto functions = this->context()->versionFunctions<gl::Global::Functions>();
    if (!functions) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to get opengl functions.", "");
    }
    if (!functions->initializeOpenGLFunctions()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to initialize opengl functions.", "");
    }

    // setup global info
    gl::Global::setContext(*this);
    gl::Global::setFunctions(*functions);

    // setup gl root
    mGLRoot.setContextAccessor(mGLContextAccessor);
    mGLRoot.setFunctions(*functions);

    // initialize opengl device info
    mGLDeviceInfo.load();
    gl::DeviceInfo::setInstance(&mGLDeviceInfo);
    mViaPoint.setGLDeviceInfo(mGLDeviceInfo);

#ifdef USE_GL_CORE_PROFILE
    // initialize default vao
    mDefaultVAO.reset(new gl::VertexArrayObject());
    mDefaultVAO->bind(); // keep binding
#endif

    mDevicePixelRatio = this->devicePixelRatioF();

    // create framebuffer for display
    mFramebuffer.reset(new QOpenGLFramebufferObject(deviceSize()));

    // create clipping buffer
    mClippingFrame.reset(new core::ClippingFrame());
    mClippingFrame->resize(deviceSize());

    // create texturizer for destination colors of the framebuffer
    mDestinationTexturizer.reset(new core::DestinationTexturizer());
    mDestinationTexturizer->resize(deviceSize());

    // create texture drawer for copying framebuffer to display
    mTextureDrawer.reset(new gl::EasyTextureDrawer());
    if (!mTextureDrawer->init()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to initialize texture drawer.", "");
    }

    mOnionSkinShader.reset(new gl::EasyShaderProgram());
    static const char* kOnionVertexShader =
        "#version 330 \n"
        "in vec2 inPosition;"
        "in vec2 inTexCoord;"
        "out vec2 vTexCoord;"
        "void main(void){"
        "  gl_Position = vec4(inPosition, 0.0, 1.0);"
        "  vTexCoord = inTexCoord;"
        "}";
    static const char* kOnionFragmentShader =
        "#version 330 \n"
        "uniform sampler2D uTexture;"
        "uniform vec3 uTint;"
        "uniform float uOpacity;"
        "in vec2 vTexCoord;"
        "layout(location = 0, index = 0) out vec4 oFragColor;"
        "void main(void){"
        "  vec4 color = texture(uTexture, vTexCoord);"
        "  oFragColor = vec4(color.rgb * uTint, color.a * uOpacity);"
        "}";
    if (!mOnionSkinShader->setVertexSource(QString(kOnionVertexShader)) ||
        !mOnionSkinShader->setFragmentSource(QString(kOnionFragmentShader)) || !mOnionSkinShader->link()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to initialize onionskin shader.", mOnionSkinShader->log());
    }

    mPainterHandle.reset(new ctrl::PainterHandle());

    GL_CHECK_ERROR();
}

void MainDisplayWidget::paintGL() {
    gl::Global::Functions& ggl = gl::Global::functions();

    if (mProject && mDriver && mViewSetting.onionSkin.enabled) {
        ensureOnionFramebuffer();
        clearFramebuffer(*mFramebuffer, false);

        const auto currentTime = mProject->currentTimeInfo();
        const int currentFrame = currentTime.frame.get();
        const auto& settings = mViewSetting.onionSkin;
        const int previousCount = qBound(0, settings.previousFrameCount, OnionSkinSettings::kMaxFramesPerSide);
        const int nextCount = qBound(0, settings.nextFrameCount, OnionSkinSettings::kMaxFramesPerSide);

        for (int distance = qMax(previousCount, nextCount); distance > 0; --distance) {
            const int previousFrame = currentFrame - distance;
            if (distance <= previousCount && previousFrame >= 0) {
                auto time = currentTime;
                time.frame.set(previousFrame);
                clearFramebuffer(*mOnionFramebuffer, true);
                renderScene(time, *mOnionFramebuffer, false);
                drawOnionSkinTexture(
                    mOnionFramebuffer->texture(), settings.previousTint, settings.opacityForDistance(distance)
                );
            }

            const int nextFrame = currentFrame + distance;
            if (distance <= nextCount && nextFrame <= currentTime.frameMax) {
                auto time = currentTime;
                time.frame.set(nextFrame);
                clearFramebuffer(*mOnionFramebuffer, true);
                renderScene(time, *mOnionFramebuffer, false);
                drawOnionSkinTexture(
                    mOnionFramebuffer->texture(), settings.nextTint, settings.opacityForDistance(distance)
                );
            }
        }

        renderScene(mProject->currentTimeInfo(), *mFramebuffer, mViewSetting.showLayerMesh);
    } else {
        clearFramebuffer(*mFramebuffer, false);
        if (mProject && mDriver) {
            renderScene(mProject->currentTimeInfo(), *mFramebuffer, mViewSetting.showLayerMesh);
        }
    }

    ggl.glBindFramebuffer(GL_FRAMEBUFFER, this->defaultFramebufferObject());

    if (mViewSetting.cutImagesByTheFrame && mProject) {
        XC_PTR_ASSERT(mRenderInfo);
        gl::Util::clearColorBuffer(0.25f, 0.25f, 0.25f, 1.0f);

        auto imageQuad = mRenderInfo->camera.screenImageQuadangle();
        const QSize screenSize = mRenderInfo->camera.screenSize();

        mTextureDrawer->draw(mFramebuffer->texture(), imageQuad, screenSize, imageQuad, screenSize);
    } else {
        mTextureDrawer->draw(mFramebuffer->texture());
    }

    ggl.glFlush();
    GL_CHECK_ERROR();
}

void MainDisplayWidget::clearFramebuffer(QOpenGLFramebufferObject& aFramebuffer, bool aTransparent) {
    if (!aFramebuffer.bind()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to bind framebuffer.", "");
    }
    gl::Util::setViewportAsActualPixels(deviceSize());
    gl::Util::resetRenderState();
    if (aTransparent) {
        gl::Util::clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
    } else {
        gl::Util::clearColorBuffer(0.25f, 0.25f, 0.25f, 1.0f);
    }
    if (!aFramebuffer.release()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to unbind framebuffer.", "");
    }
}

void MainDisplayWidget::renderScene(
    const core::TimeInfo& aTime, QOpenGLFramebufferObject& aFramebuffer, bool aShowLayerMesh
) {
    if (!aFramebuffer.bind()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to bind framebuffer.", "");
    }
    gl::Util::setViewportAsActualPixels(deviceSize());
    gl::Util::resetRenderState();
    mClippingFrame->clearTexture();
    mClippingFrame->resetClippingId();
    mDestinationTexturizer->clearTexture();

    XC_PTR_ASSERT(mRenderInfo);
    mRenderInfo->time = aTime;
    mRenderInfo->framebuffer = aFramebuffer.handle();
    mRenderInfo->dest = aFramebuffer.texture();
    mRenderInfo->isGrid = false;
    mRenderInfo->nonPosed = false;
    mRenderInfo->clippingId = 0;
    mRenderInfo->clippingFrame = mClippingFrame.data();
    mRenderInfo->destTexturizer = mDestinationTexturizer.data();
    XC_ASSERT(mRenderInfo->framebuffer != 0);
    XC_ASSERT(mRenderInfo->dest != 0);

    auto gridTarget = aShowLayerMesh ? mDriver->currentTarget() : nullptr;
    mDriver->renderGL(*mRenderInfo, gridTarget);
    GL_CHECK_ERROR();

    if (!aFramebuffer.release()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to unbind framebuffer.", "");
    }
}

void MainDisplayWidget::drawOnionSkinTexture(GLuint aTexture, const QColor& aTint, float aOpacity) {
    if (!mFramebuffer->bind()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to bind framebuffer.", "");
    }
    gl::Util::setViewportAsActualPixels(deviceSize());
    gl::Util::resetRenderState();

    static const std::array<gl::Vector2, 4> kPositions = [] {
        std::array<gl::Vector2, 4> positions;
        positions[0].set(-1.0f, -1.0f);
        positions[1].set(-1.0f, 1.0f);
        positions[2].set(1.0f, -1.0f);
        positions[3].set(1.0f, 1.0f);
        return positions;
    }();
    static const std::array<gl::Vector2, 4> kTexCoords = [] {
        std::array<gl::Vector2, 4> texCoords;
        texCoords[0].set(0.0f, 0.0f);
        texCoords[1].set(0.0f, 1.0f);
        texCoords[2].set(1.0f, 0.0f);
        texCoords[3].set(1.0f, 1.0f);
        return texCoords;
    }();

    auto& ggl = gl::Global::functions();
    ggl.glEnable(GL_BLEND);
    ggl.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    ggl.glActiveTexture(GL_TEXTURE0);
    ggl.glBindTexture(GL_TEXTURE_2D, aTexture);
    mOnionSkinShader->bind();
    mOnionSkinShader->setAttributeArray("inPosition", kPositions.data(), 4);
    mOnionSkinShader->setAttributeArray("inTexCoord", kTexCoords.data(), 4);
    mOnionSkinShader->setUniformValue("uTexture", 0);
    mOnionSkinShader->setUniformValue("uTint", QVector3D(aTint.redF(), aTint.greenF(), aTint.blueF()));
    mOnionSkinShader->setUniformValue("uOpacity", aOpacity);
    ggl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    mOnionSkinShader->release();
    ggl.glBindTexture(GL_TEXTURE_2D, 0);
    ggl.glDisable(GL_BLEND);
    if (!mFramebuffer->release()) {
        XC_FATAL_ERROR("OpenGL Error", "Failed to unbind framebuffer.", "");
    }
    GL_CHECK_ERROR();
}

void MainDisplayWidget::ensureOnionFramebuffer() {
    const QSize size = deviceSize();
    if (!mOnionFramebuffer || mOnionFramebuffer->size() != size) {
        mOnionFramebuffer.reset(new QOpenGLFramebufferObject(size));
        if (!mOnionFramebuffer->isValid()) {
            XC_FATAL_ERROR("OpenGL Error", "Failed to create onionskin framebuffer.", "");
        }
    }
}

void MainDisplayWidget::paintEvent(QPaintEvent* aEvent) {
    // try lock rendering!!
    if (!mRenderingLock.tryLockForRead())
        return;
    util::Finally unlocker([=]() { this->mRenderingLock.unlock(); });

    QOpenGLWidget::paintEvent(aEvent);

    QPainter* painter = mPainterHandle->begin(*this);
    painter->setRenderHint(QPainter::Antialiasing);

    if (mDriver) {
        XC_PTR_ASSERT(mRenderInfo);
        mDriver->renderQt(*mRenderInfo, *painter);
        GL_CHECK_ERROR();
    }
    // we must call end function
    mPainterHandle->end();
}

void MainDisplayWidget::resizeGL(int w, int h) {
    // currrent device pixel ratio (Attention that it is variable.)
    mDevicePixelRatio = this->devicePixelRatioF();
    const QSize devSize(mDevicePixelRatio * w, mDevicePixelRatio * h); // device pixel size
    const QSize absSize(w, h); // abstract pixel size

    if (mRenderInfo) {
        mRenderInfo->camera.setDevicePixelRatio(mDevicePixelRatio);
        mRenderInfo->camera.setScreenSize(absSize);
        mCanvasMover.onScreenResized();
    }
    mFramebuffer.reset();
    mFramebuffer.reset(new QOpenGLFramebufferObject(devSize.width(), devSize.height()));

    mClippingFrame.reset();
    mClippingFrame.reset(new core::ClippingFrame());
    mClippingFrame->resize(devSize);

    mDestinationTexturizer->resize(devSize);

    if (mProjectTabBar) {
        mProjectTabBar->updateTabPosition(absSize);
    }
    GL_CHECK_ERROR();
}

void MainDisplayWidget::mouseMoveEvent(QMouseEvent* aEvent) {
    if (mRenderInfo) {
        if (mAbstractCursor.setMouseMove(aEvent, mRenderInfo->camera)) {
            if (mIsAdjustingBrushRadius) {
                const Qt::KeyboardModifiers modifiers = aEvent->modifiers();
                if (mDriver && mDriver->canAdjustBrushRadius() &&
                    modifiers.testFlag(Qt::ControlModifier) && modifiers.testFlag(Qt::ShiftModifier) &&
                    (aEvent->buttons() & Qt::LeftButton)) {
                    mBrushRadiusDragRemainder += qRound(mAbstractCursor.screenVel().x());
                    const int steps = mBrushRadiusDragRemainder / 5;
                    if (steps != 0) {
                        mBrushRadiusDragRemainder -= steps * 5;
                        onFFDBrushRadiusAdjust(steps);
                    }
                } else {
                    mIsAdjustingBrushRadius = false;
                }
            }

            if (!mIsSuppressingBrushStroke || mIsAdjustingBrushRadius) {
                updateCursor();
            }
            // if (!mUsingTablet) qDebug() << "move" << aEvent->pos();
        }

        const bool changed = mMovingCanvasByKey && mAbstractCursor.isPressedRight()
            ? mCanvasMover.updateByDragZoom(mAbstractCursor.screenPos(), mAbstractCursor.screenVel())
            : mCanvasMover.updateByMove(
                  mAbstractCursor.screenPos(),
                  mAbstractCursor.screenVel(),
                  mAbstractCursor.isPressedLeft(),
                  mAbstractCursor.isPressedMiddle(),
                  mAbstractCursor.isPressedRight()
              );
        if (changed) {
            updateRender();
        }
    }
}

void MainDisplayWidget::mousePressEvent(QMouseEvent* aEvent) {
    if (mRenderInfo) {
        if (mAbstractCursor.setMousePress(aEvent, mRenderInfo->camera)) {
            if (aEvent->button() == Qt::LeftButton && aEvent->modifiers().testFlag(Qt::ControlModifier) &&
                aEvent->modifiers().testFlag(Qt::ShiftModifier) && mDriver &&
                mDriver->beginBrushRadiusAdjustment()) {
                mIsAdjustingBrushRadius = true;
                mIsSuppressingBrushStroke = true;
                mBrushRadiusDragRemainder = 0;
            }

            updateCursor();
            // if (!mUsingTablet) qDebug() << "press";

            if (mViaPoint.mouseSetting().middleMouseMoveCanvas && aEvent->button() == Qt::MouseButton::MidButton) {
                mMovingCanvasByMiddleMouseButton = true;
                mCanvasMover.setDragAndMove(
                    mMovingCanvasByKey || mMovingCanvasByTool || mMovingCanvasByMiddleMouseButton
                );
            }
        }
    }
}

void MainDisplayWidget::mouseReleaseEvent(QMouseEvent* aEvent) {
    if (mRenderInfo) {
        if (mAbstractCursor.setMouseRelease(aEvent, mRenderInfo->camera)) {
            if (!mIsSuppressingBrushStroke || mIsAdjustingBrushRadius) {
                updateCursor();
            }
            // if (!mUsingTablet) qDebug() << "release";

            if (aEvent->button() == Qt::MouseButton::MidButton) {
                mMovingCanvasByMiddleMouseButton = false;
                mCanvasMover.setDragAndMove(
                    mMovingCanvasByKey || mMovingCanvasByTool || mMovingCanvasByMiddleMouseButton
                );
            }
        }
    }

    if (aEvent->button() == Qt::LeftButton && mIsSuppressingBrushStroke) {
        if (mDriver) {
            mDriver->endBrushRadiusAdjustment();
        }
        mIsAdjustingBrushRadius = false;
        mIsSuppressingBrushStroke = false;
        mBrushRadiusDragRemainder = 0;
    }
}

void MainDisplayWidget::wheelEvent(QWheelEvent* aEvent) {
    if (mCanvasMover.updateByWheel(
            QVector2D(aEvent->position()), aEvent->angleDelta().y(), mViaPoint.mouseSetting().invertMainViewScaling
        )) {
        updateRender();
    }
}

void MainDisplayWidget::tabletEvent(QTabletEvent* aEvent) {
    /// Tablet behavior is difference between mac and windows. It's Qt's bug?
    /// In windows, Duplicate mouse events occur while operating a tablet.
#ifdef Q_OS_MAC
    if (mRenderInfo) {
        if (mAbstractCursor.setTabledEvent(aEvent, mRenderInfo->camera)) {
            updateCursor();
        }
    }
    if (mCanvasMover.updateByMove(
            mAbstractCursor.screenPos(),
            mAbstractCursor.screenVel(),
            mAbstractCursor.isPressedLeft(),
            mAbstractCursor.isPressedMiddle(),
            mAbstractCursor.isPressedRight()
        )) {
        updateRender();
    }
#else
    mAbstractCursor.setTabletPressure(aEvent);
#endif
    aEvent->accept();
}

void MainDisplayWidget::onVisualUpdated() { updateRender(); }

void MainDisplayWidget::onToolChanged(ctrl::ToolType aType) {
    if (mIsSuppressingBrushStroke) {
        if (mDriver) {
            mDriver->endBrushRadiusAdjustment();
        }
        mIsAdjustingBrushRadius = false;
    }

    if (aType == ctrl::ToolType_Cursor) {
        this->setCursor(Qt::OpenHandCursor);
        mMovingCanvasByTool = true;
        mCanvasMover.setDragAndMove(mMovingCanvasByKey || mMovingCanvasByTool);
    } else {
        this->setCursor(Qt::ArrowCursor);
        mMovingCanvasByTool = false;
        mCanvasMover.setDragAndMove(mMovingCanvasByKey || mMovingCanvasByTool);
    }
}

void MainDisplayWidget::onFinalizeTool(ctrl::ToolType) {
    mAbstractCursor.suspendEvent([=]() { updateCursor(); });
    mAbstractCursor.resumeEvent();
}

void MainDisplayWidget::onViewSettingChanged(const MainViewSetting& aSetting) {
    mViewSetting = aSetting;

    if (mViewSetting.resetRotateView) {
        mCanvasMover.resetRotation();
    } else if (mViewSetting.rotateViewACW) {
        mCanvasMover.rotate(qDegreesToRadians(-15.0f));
    } else if (mViewSetting.rotateViewCW) {
        mCanvasMover.rotate(qDegreesToRadians(15.0f));
    }

    updateRender();
}

void MainDisplayWidget::onProjectAttributeUpdated() {
    if (mProject && mRenderInfo) {
        const QSize newSize = mProject->attribute().imageSize();
        if (newSize != mRenderInfo->camera.imageSize()) {
            mRenderInfo->camera.setImageSize(newSize);
        }
    }
}

void MainDisplayWidget::updateCursor() {
    if (mDriver) {
        XC_PTR_ASSERT(mRenderInfo);
        if (mDriver->updateCursor(mAbstractCursor, mRenderInfo->camera)) {
            updateRender();
        }
    }
}

} // namespace gui
