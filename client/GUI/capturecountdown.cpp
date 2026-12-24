#include "capturecountdown.h"

#include <QApplication>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QTimer>

namespace {

constexpr int kWindowWidth = 420;
constexpr int kWindowHeight = 72;
constexpr int kScreenMargin = 24;      // отступ от правого нижнего угла экрана
constexpr int kTickIntervalMs = 100;   // частота обновления текста отсчёта

}  // namespace

CaptureCountdown::CaptureCountdown(int countdown_ms, QWidget* parent)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool),
      countdown_ms_(countdown_ms) {
    setObjectName(QStringLiteral("ocr_capture_countdown"));
    setAttribute(Qt::WA_TranslucentBackground, false);
    setFixedSize(kWindowWidth, kWindowHeight);

    // Правый нижний угол основного экрана (доступная область, т.е. без панели
    // задач); координаты логические, Qt сам учтёт DPI.
    const QScreen* screen = QGuiApplication::primaryScreen();
    const QRect available =
        screen ? screen->availableGeometry() : QRect(0, 0, kWindowWidth, kWindowHeight);
    move(available.right() - kWindowWidth - kScreenMargin + 1,
         available.bottom() - kWindowHeight - kScreenMargin + 1);

    // Esc ловим фильтром на уровне приложения (как ScreenSelector): фокус
    // может быть и на другом окне, пока пользователь не кликнул по отсчёту.
    qApp->installEventFilter(this);

    elapsed_.start();

    tick_timer_ = new QTimer(this);
    tick_timer_->setInterval(kTickIntervalMs);
    connect(tick_timer_, &QTimer::timeout, this, [this]() {
        const int remaining = countdown_ms_ - static_cast<int>(elapsed_.elapsed());
        if (remaining <= 0) {
            Finish(true);  // время вышло - снимаем
            return;
        }
        update();  // перерисовать оставшиеся секунды
    });
    tick_timer_->start();

    show();
    raise();
    activateWindow();
}

CaptureCountdown::~CaptureCountdown() {
    if (qApp) {
        qApp->removeEventFilter(this);  // на случай уничтожения до Finish
    }
}

bool CaptureCountdown::eventFilter(QObject* watched, QEvent* event) {
    if (!finished_ && event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Escape) {
            Finish(false);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void CaptureCountdown::mousePressEvent(QMouseEvent* event) {
    if (finished_) {
        return;
    }
    if (event->button() == Qt::LeftButton) {
        // Пользователь уже переключился - не ждём остатка отсчёта.
        Finish(true);
    } else if (event->button() == Qt::RightButton) {
        Finish(false);
    }
}

void CaptureCountdown::paintEvent(QPaintEvent*) {
    const int remaining_ms =
        finished_ ? 0 : countdown_ms_ - static_cast<int>(elapsed_.elapsed());
    const double remaining_s = qMax(0, remaining_ms) / 1000.0;

    QPainter painter(this);
    painter.fillRect(rect(), QColor(24, 24, 24));
    painter.setPen(QPen(QColor(255, 200, 60), 2));
    painter.drawRect(rect().adjusted(0, 0, -1, -1));

    QFont bold = font();
    bold.setBold(true);
    bold.setPixelSize(17);
    painter.setFont(bold);
    painter.setPen(Qt::white);
    painter.drawText(QRect(12, 8, width() - 24, 24),
                     Qt::AlignVCenter | Qt::AlignLeft,
                     QStringLiteral("Снимок экрана через %1 с - переключитесь на нужное окно")
                         .arg(remaining_s, 0, 'f', 1));

    painter.setFont(font());
    painter.setPen(QColor(190, 190, 190));
    painter.drawText(QRect(12, 36, width() - 24, 24),
                     Qt::AlignVCenter | Qt::AlignLeft,
                     QStringLiteral("Esc или правая кнопка - отмена, клик - снять сейчас."));
}

void CaptureCountdown::Finish(bool triggered) {
    if (finished_) {
        return;
    }
    finished_ = true;
    if (tick_timer_) {
        tick_timer_->stop();
    }
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    hide();
    deleteLater();
    if (triggered) {
        emit Triggered();
    } else {
        emit Cancelled();
    }
}
