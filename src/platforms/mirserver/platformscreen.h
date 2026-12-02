/*
 * Copyright (C) 2013-2016 Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3, as published by
 * the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranties of MERCHANTABILITY,
 * SATISFACTORY QUALITY, or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef QTMIR_PLATFORMSCREEN_H
#define QTMIR_PLATFORMSCREEN_H

#include "clientbufferpassthrough.h"

#include <atomic>
#include <vector>

// Qt
#include <QObject>
#include <QScopedPointer>
#include <QTimer>
#include <qpa/qplatformscreen.h>
#include <QtSensors/QOrientationReading>

// Mir
#include <mir/version.h>
#include <mir_toolkit/common.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
#include <mir/graphics/platform.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 31, 0)
#include <mir/graphics/rendering_providers.h>
#endif
#endif

// local
#include "qtmir/types.h"
#include <miroil/display_configuration_storage.h>
#include "cursor.h"
#include "screenplatformwindow.h"

// std
#include <memory>

class OrientationSensor;
namespace mir {
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    namespace graphics {
        class DisplaySink; class DisplaySyncGroup; class DisplayConfigurationOutput;
        namespace gl { class OutputSurface; }
    }
#else
    namespace graphics { class DisplayBuffer; class DisplaySyncGroup; class DisplayConfigurationOutput; }
    namespace renderer { namespace gl { class RenderTarget; }}
#endif
}

class PlatformScreen : public QObject,
                       public QPlatformScreen
{
    Q_OBJECT
public:
    PlatformScreen(const mir::graphics::DisplayConfigurationOutput &, const std::shared_ptr<OrientationSensor>);
    ~PlatformScreen();

    // QPlatformScreen methods.
    QRect geometry() const override { return m_geometry; }
    int depth() const override { return m_depth; }
    QImage::Format format() const override { return m_format; }
    qreal devicePixelRatio() const override { return m_devicePixelRatio; }
    QSizeF physicalSize() const override { return m_physicalSize; }
    qreal refreshRate() const override { return m_refreshRate; }
    Qt::ScreenOrientation nativeOrientation() const override { return m_nativeOrientation; }
    Qt::ScreenOrientation orientation() const override { return m_currentOrientation; }
    QPlatformCursor *cursor() const override;
    QString name() const override;
    QWindow *topLevelAt(const QPoint &point) const;

    bool used() const { return m_used; }
    float scale() const { return m_scale; }
    float* scaleRef() { return &m_scale; }
    qtmir::FormFactor formFactor() const { return m_formFactor; }
    MirPowerMode powerMode() const { return m_powerMode; }
    miroil::DisplayId displayId() const { return m_displayId; }
    qtmir::OutputTypes outputType() const { return m_type; }
    uint32_t currentModeIndex() const { return m_currentModeIndex; }
    bool isActive() const { return m_isActive; }

    typedef QPair<qreal, QSize> Mode;
    QList<Mode> availableModes() const;

    const QVector<ScreenPlatformWindow*>& windows() const { return m_screenWindows; }
    ScreenPlatformWindow* primaryWindow() const;

    // QObject methods.
    void customEvent(QEvent* event) override;

    // To make it testable
    bool orientationSensorEnabled();

    void setActive(bool active);

    void destroyWindows();

Q_SIGNALS:
    void primaryWindowChanged(ScreenPlatformWindow* window);

    void usedChanged();
    void nameChanged();
    void outputTypeChanged();
    void scaleChanged();
    void formFactorChanged();
    void orientationChanged();
    void powerModeChanged();
    void currentModeIndexChanged();
    void positionChanged();
    void modeChanged();
    void physicalSizeChanged();
    void availableModesChanged();
    void activeChanged(bool active);

public Q_SLOTS:
   void onOrientationReadingChanged(QOrientationReading::Orientation);

    void activate();

protected:
    void addWindow(ScreenPlatformWindow *window);
    void removeWindow(ScreenPlatformWindow *window);

    void setMirDisplayConfiguration(const mir::graphics::DisplayConfigurationOutput &, bool notify = true);
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    void setMirDisplaySink(mir::graphics::GLRenderingProvider &, mir::graphics::DisplaySink *, mir::graphics::DisplaySyncGroup *);
    // Mir's sink and group are gone (the output is off, or about to be
    // matched again): nothing may be shown through them until the next
    // setMirDisplaySink().
    void forgetMirDisplaySink();
    // The output surface, and with it the GL context Qt renders with,
    // outlives Mir's sink: a hidden window may keep its scene graph.
    bool keepsGraphicsWhenHidden() const { return m_sinkOnHardware; }
#else
    void setMirDisplayBuffer(mir::graphics::DisplayBuffer *, mir::graphics::DisplaySyncGroup *);
    // Mir 1: the render target is the display buffer's own, replaced with it.
    bool keepsGraphicsWhenHidden() const { return false; }
#endif
    void swapBuffers();
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
    // Client buffers for the sink to show below this frame (see clientbufferpassthrough.h);
    // placements[i] goes with elements[i]. Other than plain placements only when passBelowCanPlace().
    void passBelow(std::vector<mir::graphics::ClientBufferPassthroughSink::Element> const &elements,
                   std::vector<qtmir::ClientBufferPassthrough::Placement> const &placements);
    // Whether the sink shows them cropped, turned or mirrored as well (its can_place()).
    bool passBelowCanPlace();
#endif
    void makeCurrent();
    void doneCurrent();

private:
    bool internalDisplay() const;

    bool m_used;
    QRect m_geometry;
    int m_depth;
    QImage::Format m_format;
    qreal m_devicePixelRatio;
    QSizeF m_physicalSize;
    qreal m_refreshRate;
    float m_scale;
    qtmir::FormFactor m_formFactor;
    uint32_t m_currentModeIndex;
    bool m_sensorEnabled;
    QList<PlatformScreen::Mode> m_availableModes;
    bool m_isActive;

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    std::unique_ptr<mir::graphics::gl::OutputSurface> m_outputSurface;
    mir::graphics::DisplaySink *m_displaySink;
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
    // The sink's can_place(); -1: not asked since the sink was set
    std::atomic<int> m_passBelowCanPlace{-1};
#endif
    mir::graphics::DisplaySink *m_lastDisplaySink = nullptr;
    QSize m_outputSurfaceSize;
    bool m_sinkOnHardware = false;
#else
    mir::renderer::gl::RenderTarget *m_renderTarget;
#endif
    mir::graphics::DisplaySyncGroup *m_displayGroup;
    miroil::DisplayId m_displayId;
    qtmir::OutputTypes m_type;
    MirPowerMode m_powerMode;

    Qt::ScreenOrientation m_nativeOrientation;
    Qt::ScreenOrientation m_currentOrientation;

    QVector<ScreenPlatformWindow*> m_screenWindows;

    QScopedPointer<qtmir::Cursor> m_cursor;

    friend class ScreensModel;
    friend class ScreenPlatformWindow;
};

#endif // QTMIR_PLATFORMSCREEN_H
