#include "screencapture.h"

#include <QGuiApplication>
#include <QPainter>
#include <QPixmap>
#include <QScreen>

#ifdef PB_HAVE_QTDBUS
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QEventLoop>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#endif

#include <cmath>

namespace ocr_internal {

// ---------------------------------------------------------------------------
// Прямой захват через Qt: Windows (GDI) и X11/RED OS (xcb).
// QScreen::grabWindow(0) возвращает снимок одного экрана; снимки всех экранов
// склеиваются в один образ виртуального рабочего стола. Отображение
// «логические координаты -> пиксель снимка» (ScreenCaptureBlock) строится
// здесь же и затем переиспользуется окном выделения, так что мониторы с
// разным DPI и отрицательными координатами согласованы.
// ---------------------------------------------------------------------------
class QtGrabBackend : public ScreenCaptureBackend {
public:
    QString name() const override { return QStringLiteral("qt-grab"); }

    ScreenCaptureResult CaptureDesktop() override {
        ScreenCaptureResult result;
        const QList<QScreen*> screens = QGuiApplication::screens();
        if (screens.isEmpty()) {
            result.error = QStringLiteral("Не найдено ни одного экрана: захват невозможен.");
            return result;
        }

        // Логические границы виртуального рабочего стола: мониторы левее/выше
        // основного начинаются с отрицательных координат.
        QRectF bounds;
        for (const QScreen* screen : screens) {
            bounds = bounds.united(QRectF(screen->geometry()));
        }

        // Расчётные физические блоки: смещение = логическое смещение * DPR.
        QVector<ScreenCaptureBlock> blocks;
        blocks.reserve(screens.size());
        QSizeF composed_size(0, 0);
        for (const QScreen* screen : screens) {
            ScreenCaptureBlock block;
            block.logical_geometry = screen->geometry();
            block.dpr = screen->devicePixelRatio();
            const QPointF offset_logical(QPointF(screen->geometry().topLeft()) - bounds.topLeft());
            block.image_offset = QPoint(std::lround(offset_logical.x() * block.dpr),
                                        std::lround(offset_logical.y() * block.dpr));
            blocks.append(block);
            // Ожидаемый физический размер (расчёт; факт уточним после снимка).
            composed_size.setWidth(qMax<qreal>(composed_size.width(),
                block.image_offset.x() + screen->geometry().width() * block.dpr));
            composed_size.setHeight(qMax<qreal>(composed_size.height(),
                block.image_offset.y() + screen->geometry().height() * block.dpr));
        }

        QImage composed(std::lround(composed_size.width()), std::lround(composed_size.height()),
                        QImage::Format_RGB888);
        if (composed.isNull()) {
            result.error = QStringLiteral("Недостаточно памяти для снимка рабочего стола.");
            return result;
        }
        composed.fill(Qt::black);

        bool any_grabbed = false;
        for (int i = 0; i < screens.size(); ++i) {
            // grabWindow(0) снимает весь экран. В Qt6 у результата выставлен
            // DPR, в Qt5 - нет; в обоих случаях данные toImage() - физические
            // пиксели, размер берём у QImage.
            const QImage part = screens[i]->grabWindow(0).toImage();
            if (part.isNull() || part.width() <= 0 || part.height() <= 0) {
                continue;  // экран не снялся - пробуем остальные
            }
            blocks[i].image_size = QSizeF(part.width(), part.height());
            QPainter painter(&composed);
            painter.drawImage(blocks[i].image_offset, part);
            any_grabbed = true;
        }
        if (!any_grabbed) {
            result.error = QStringLiteral("Не удалось получить снимок экрана "
                                          "(все экраны вернули пустые изображения).");
            return result;
        }

        // Итоговый размер - по факту (на дробных DPI расчёт и факт могут
        // отличаться на пиксель); лишнее отрезаем.
        QSizeF actual(0, 0);
        for (const ScreenCaptureBlock& block : blocks) {
            actual.setWidth(qMax<qreal>(actual.width(),
                block.image_offset.x() + block.image_size.width()));
            actual.setHeight(qMax<qreal>(actual.height(),
                block.image_offset.y() + block.image_size.height()));
        }
        const QSize final_size(std::lround(actual.width()), std::lround(actual.height()));
        if (final_size != composed.size()) {
            composed = composed.copy(0, 0, final_size.width(), final_size.height());
        }

        result.success = true;
        result.is_live_desktop = true;
        result.desktop_bounds = bounds;
        result.blocks = blocks;
        result.image = composed;
        return result;
    }
};

#ifdef PB_HAVE_QTDBUS

// ---------------------------------------------------------------------------
// XDG Desktop Portal (Screenshot) - для Wayland, где прямой захват экрана
// запрещён протоколом. Портал сам запрашивает разрешение пользователя и
// отдаёт файл со снимком; снимок затем показывается в собственном окне
// выделения (альтернативный сценарий из ТЗ).
//
// ВАЖНО: поддержка Wayland не заявляется, пока не проверена на реальной
// RED OS-сессии; это запасной механизм.
// ---------------------------------------------------------------------------
class PortalScreenshotBackend : public QObject, public ScreenCaptureBackend {
    Q_OBJECT

public:
    QString name() const override { return QStringLiteral("xdg-portal"); }

    ScreenCaptureResult CaptureDesktop() override {
        ScreenCaptureResult result;
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            result.error = QStringLiteral("Системная шина D-Bus недоступна: "
                                          "захват экрана через XDG Portal невозможен.");
            return result;
        }

        // Путь запроса известен заранее (спецификация портала); подписку
        // ставим ДО вызова, чтобы не потерять ответ.
        const QString token = "patientbase_" + QUuid::createUuid().toString(QUuid::Id128);
        QString sender = bus.baseService();
        sender.remove(QLatin1Char(':'));
        sender.replace(QLatin1Char('.'), QLatin1Char('_'));
        const QString request_path =
            QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);

        const char* kSlot = SLOT(OnPortalResponse(uint, QVariantMap));
        if (!bus.connect(QStringLiteral("org.freedesktop.portal.Desktop"), request_path,
                         QStringLiteral("org.freedesktop.portal.Request"),
                         QStringLiteral("Response"), this, kSlot)) {
            result.error = QStringLiteral("Не удалось подписаться на ответ XDG Portal.");
            return result;
        }

        // Ожидание разрешения пользователя может быть долгим.
        QEventLoop response_loop;
        uint portal_response = 1;  // 1 = отказ по умолчанию
        QVariantMap portal_results;
        const auto forward = [&](uint code, const QVariantMap& results) {
            portal_response = code;
            portal_results = results;
            response_loop.quit();
        };
        connect(this, &PortalScreenshotBackend::PortalResponse, this, forward);

        QDBusMessage call = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.portal.Desktop"),
            QStringLiteral("/org/freedesktop/portal/desktop"),
            QStringLiteral("org.freedesktop.portal.Screenshot"),
            QStringLiteral("Screenshot"));
        QVariantMap options;
        options.insert(QStringLiteral("handle_token"), token);
        // Без интерактивного пикера: нужен весь экран, область выделит
        // пользователь уже в нашем окне поверх полученного снимка.
        options.insert(QStringLiteral("interactive"), false);
        call << QString() << options;

        QDBusPendingCall pending = bus.asyncCall(call);
        QString method_error;
        if (!WaitForReply(pending, 10000, &method_error)) {
            bus.disconnect(QStringLiteral("org.freedesktop.portal.Desktop"), request_path,
                           QStringLiteral("org.freedesktop.portal.Request"),
                           QStringLiteral("Response"), this, kSlot);
            result.error = method_error.isEmpty()
                ? QStringLiteral("XDG Portal не ответил на запрос снимка экрана.")
                : method_error;
            return result;
        }

        QTimer give_up;
        give_up.setSingleShot(true);
        connect(&give_up, &QTimer::timeout, &response_loop, &QEventLoop::quit);
        give_up.start(180000);  // 3 минуты на диалог разрешения
        response_loop.exec();
        const bool timed_out = !give_up.isActive();

        bus.disconnect(QStringLiteral("org.freedesktop.portal.Desktop"), request_path,
                       QStringLiteral("org.freedesktop.portal.Request"),
                       QStringLiteral("Response"), this, kSlot);

        if (timed_out) {
            result.error = QStringLiteral("Время ожидания разрешения на захват экрана истекло.");
            return result;
        }
        if (portal_response != 0) {
            result.error = QStringLiteral("Пользователь не предоставил разрешение на "
                                          "захват экрана (код %1).").arg(portal_response);
            return result;
        }

        const QString uri = portal_results.value(QStringLiteral("uri")).toString();
        if (uri.isEmpty()) {
            result.error = QStringLiteral("XDG Portal не вернул файл со снимком экрана.");
            return result;
        }
        const QString file_path = QUrl(uri).toLocalFile();
        QImage shot(file_path);
        if (shot.isNull()) {
            result.error = QStringLiteral("Не удалось прочитать системный снимок экрана: %1")
                               .arg(file_path);
            return result;
        }

        result.success = true;
        result.is_live_desktop = false;  // снимок не привязан к живому столу
        result.image = shot.convertToFormat(QImage::Format_RGB888);
        return result;
    }

private slots:
    // Приём DBus-сигнала Response(u, a{sv}) и пересылка в event loop.
    void OnPortalResponse(uint response, const QVariantMap& results) {
        emit PortalResponse(response, results);
    }

signals:
    void PortalResponse(uint response, const QVariantMap& results);

private:
    // Ждём ответ метода (не ответ пользователя). true = метод отработал.
    static bool WaitForReply(const QDBusPendingCall& pending, int timeout_ms,
                             QString* error_text) {
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        QDBusPendingCallWatcher watcher(pending, &loop);
        QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &loop, &QEventLoop::quit);
        timer.start(timeout_ms);
        loop.exec();
        if (!watcher.isFinished()) {
            return false;
        }
        if (watcher.reply().type() == QDBusMessage::ErrorMessage && error_text) {
            *error_text = QStringLiteral("XDG Portal: %1").arg(watcher.reply().errorMessage());
            return false;
        }
        return true;
    }
};

bool PortalServiceAvailable() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return false;
    }
    return bus.interface()->isServiceRegistered(QStringLiteral("org.freedesktop.portal.Desktop"));
}

#endif  // PB_HAVE_QTDBUS

}  // namespace ocr_internal

#include "screencapture.moc"

ScreenCaptureBackend::~ScreenCaptureBackend() = default;

QString ScreenCapture::PlatformDescription() {
    QString description = QStringLiteral("Платформа Qt: %1")
                              .arg(QGuiApplication::platformName());
#ifdef PB_HAVE_QTDBUS
    if (ocr_internal::PortalServiceAvailable()) {
        description += QStringLiteral(", XDG Desktop Portal доступен");
    }
#endif
    return description;
}

std::unique_ptr<ScreenCaptureBackend> ScreenCapture::CreateBackend(QString* error) {
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    const QString platform = QGuiApplication::platformName();
    if (platform.startsWith(QStringLiteral("wayland"))) {
#ifdef PB_HAVE_QTDBUS
        if (ocr_internal::PortalServiceAvailable()) {
            return std::unique_ptr<ScreenCaptureBackend>(new ocr_internal::PortalScreenshotBackend());
        }
        if (error) {
            *error = QStringLiteral(
                "В Wayland-сессии захват экрана возможен только через XDG Desktop Portal,\n"
                "но сервис org.freedesktop.portal.Desktop не найден.\n"
                "Установите xdg-desktop-portal и его backend для вашего окружения\n"
                "или выполните вход в X11-сессию (Xorg).");
        }
        return nullptr;
#else
        if (error) {
            *error = QStringLiteral("Сборка без поддержки XDG Desktop Portal не может "
                                    "захватывать экран в Wayland-сессии.");
        }
        return nullptr;
#endif
    }
    // xcb и прочие X11-сессии: прямой захват через Qt.
#endif
    if (QGuiApplication::screens().isEmpty()) {
        if (error) {
            *error = QStringLiteral("Не найдено ни одного экрана: захват невозможен.");
        }
        return nullptr;
    }
    return std::unique_ptr<ScreenCaptureBackend>(new ocr_internal::QtGrabBackend());
}
