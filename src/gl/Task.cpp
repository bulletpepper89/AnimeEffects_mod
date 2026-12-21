#include "XC.h"
#include "gl/Task.h"
#include "gl/Util.h"
#include "gl/ExtendShader.h"
#include "gl/Global.h"

namespace gl {

Task::Task(): mPending(false) {}

Task::~Task() = default;

void Task::request() {
    onRequested();

    Global::Functions& ggl = Global::functions();
    ggl.glFlush();
    XC_ASSERT(ggl.glGetError() == GL_NO_ERROR);
    mPending = true;
}

bool Task::isRunning() const {
    if (!mPending)
        return false;

    // OpenGL 3.0 has no core sync objects, so this readiness check must block.
    Global::functions().glFinish();
    return false;
}

void Task::finish() {
    Global::Functions& ggl = Global::functions();

    if (mPending)
        ggl.glFinish();
    XC_ASSERT(ggl.glGetError() == GL_NO_ERROR);
    mPending = false;
    onFinished();
}

} // namespace gl
