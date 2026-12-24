#ifndef CAPTURECOUNTDOWN_H
#define CAPTURECOUNTDOWN_H

#include <QElapsedTimer>
#include <QWidget>

class QTimer;

// Окно обратного отсчёта перед снимком экрана для OCR.
//
// Показывается, когда главное окно PatientBase уже свёрнуто: пользователь
// успевает переключиться на нужное приложение (мышь и клавиатура свободны,
// оверлея ещё нет). Итог:
//   - истёк таймер или пользователь кликнул по окну -> Triggered;
//   - Esc (или правая кнопка) -> Cancelled;
// после любого исхода объект удаляет себя (deleteLater).
//
// Задержка намеренно НЕ вынесена в settings.ini: 5 c достаточно
// (kCountdownMs); при необходимости меняем константу. Параметр конструктора
// остаётся для автотестов.
class CaptureCountdown : public QWidget
{
    Q_OBJECT

public:
    static constexpr int kCountdownMs = 5000;

    explicit CaptureCountdown(int countdown_ms = kCountdownMs, QWidget* parent = nullptr);
    ~CaptureCountdown() override;

signals:
    // Время вышло или пользователь попросил снять сейчас.
    void Triggered();
    // Пользователь отменил захват (Esc/правая кнопка).
    void Cancelled();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    // Идемпотентное завершение: снимает фильтр, удаляет окно, шлёт сигнал.
    void Finish(bool triggered);

    int countdown_ms_;
    QElapsedTimer elapsed_;
    QTimer* tick_timer_ = nullptr;
    bool finished_ = false;
};

#endif // CAPTURECOUNTDOWN_H
