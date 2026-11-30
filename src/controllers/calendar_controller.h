#pragma once

#include "../application/application_service_graph.h"
#include "../application/storage_operation_router.h"
#include "../domain/clock.h"
#include "../models/calendar_months_model.h"
#include "../models/tasks_model.h"

#include <QObject>
#include <QTimer>
#include <QVariantMap>

namespace something::controllers {

class CalendarController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(something::models::CalendarMonthsModel *months READ months CONSTANT)
    Q_PROPERTY(something::models::TasksModel *tasks READ tasks CONSTANT)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    Q_PROPERTY(bool markersLoading READ markersLoading NOTIFY stateChanged)
    Q_PROPERTY(int visibleYear READ visibleYear NOTIFY stateChanged)
    Q_PROPERTY(QString todayDate READ todayDate NOTIFY stateChanged)
    Q_PROPERTY(QString selectedDate READ selectedDate NOTIFY stateChanged)
    Q_PROPERTY(QString selectedDateLabel READ selectedDateLabel NOTIFY stateChanged)
    Q_PROPERTY(QString rangeLabel READ rangeLabel NOTIFY stateChanged)
    Q_PROPERTY(QString summary READ summary NOTIFY stateChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY stateChanged)
    Q_PROPERTY(QString markerErrorMessage READ markerErrorMessage NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap selectedSchedules READ selectedSchedules NOTIFY stateChanged)
    Q_PROPERTY(QVariantList selectedReleaseEvents READ selectedReleaseEvents NOTIFY stateChanged)
    Q_PROPERTY(bool showGameReleases READ showGameReleases NOTIFY stateChanged)
    Q_PROPERTY(bool releaseVisibilityLoaded READ releaseVisibilityLoaded NOTIFY stateChanged)
    Q_PROPERTY(bool releaseVisibilitySaving READ releaseVisibilitySaving NOTIFY stateChanged)
    Q_PROPERTY(QString releaseVisibilityError READ releaseVisibilityError NOTIFY stateChanged)
    Q_PROPERTY(QString releaseEventsErrorMessage READ releaseEventsErrorMessage NOTIFY stateChanged)

public:
    CalendarController(application::ApplicationServiceGraph *graph,
                       const domain::Clock *clock, QObject *parent = nullptr);

    models::CalendarMonthsModel *months() noexcept { return &m_months; }
    models::TasksModel *tasks() noexcept { return &m_tasks; }
    bool ready() const noexcept { return m_ready; }
    bool loading() const noexcept { return m_loading; }
    bool markersLoading() const noexcept { return m_markersLoading; }
    int visibleYear() const noexcept { return m_visibleYear; }
    QString todayDate() const;
    QString selectedDate() const { return m_selectedDate; }
    QString selectedDateLabel() const { return m_selectedDateLabel; }
    QString rangeLabel() const { return m_rangeLabel; }
    QString summary() const { return m_summary; }
    QString errorMessage() const { return m_errorMessage; }
    QString markerErrorMessage() const { return m_markerErrorMessage; }
    QVariantMap selectedSchedules() const { return m_selectedSchedules; }
    QVariantList selectedReleaseEvents() const { return m_selectedReleaseEvents; }
    bool showGameReleases() const noexcept { return m_showGameReleases; }
    bool releaseVisibilityLoaded() const noexcept { return m_releaseVisibilityLoaded; }
    bool releaseVisibilitySaving() const noexcept { return m_releaseVisibilitySaving; }
    QString releaseVisibilityError() const { return m_releaseVisibilityError; }
    QString releaseEventsErrorMessage() const { return m_releaseEventsErrorMessage; }

    Q_INVOKABLE void previousYear();
    Q_INVOKABLE void nextYear();
    Q_INVOKABLE void goToday();
    Q_INVOKABLE void setPageVisible(bool visible);
    Q_INVOKABLE void selectDate(const QString &isoDate);
    Q_INVOKABLE void refreshSelectedDate();
    Q_INVOKABLE void setShowGameReleases(bool visible);

public slots:
    void onTaskMutation(qint64 taskId, const QVariantMap &currentTask, bool deleted);
    void refreshScheduleData();

signals:
    void stateChanged();

private:
    enum class Action { SelectedDate, YearMarkers, LoadReleaseVisibility,
                        SaveReleaseVisibility };
    using OperationRouter = application::StorageOperationRouter<Action>;
    void onLifecycleChanged(application::ApplicationLifecycle::State state);
    void updateCalendarModel();
    void updateLabels();
    void loadSelectedDate(bool clearRows);
    void loadYearIndicators(bool clearExisting = false);
    void loadReleaseVisibility();
    void onStorageFinished(quint64 operationId, const QVariantMap &values,
                           domain::AppError error);
    void setError(QString message);

    application::ApplicationServiceGraph *m_graph{nullptr};
    const domain::Clock *m_clock{nullptr};
    models::CalendarMonthsModel m_months;
    models::TasksModel m_tasks;
    QTimer m_clockTimer;
    OperationRouter m_pending;
    QVariantMap m_dateMarkers;
    QVariantMap m_selectedSchedules;
    QVariantList m_selectedReleaseEvents;
    QDate m_observedLocalDate;
    int m_visibleYear{0};
    quint64 m_dateOperationId{0};
    quint64 m_yearOperationId{0};
    quint64 m_visibilityOperationId{0};
    bool m_ready{false};
    bool m_pageVisible{false};
    bool m_loading{false};
    bool m_markersLoading{false};
    bool m_showGameReleases{true};
    bool m_releaseVisibilityLoaded{false};
    bool m_releaseVisibilityLoading{false};
    bool m_releaseVisibilitySaving{false};
    bool m_visibilityBeforeSave{true};
    QString m_selectedDate;
    QString m_selectedDateLabel;
    QString m_rangeLabel;
    QString m_summary;
    QString m_errorMessage;
    QString m_markerErrorMessage;
    QString m_releaseVisibilityError;
    QString m_releaseEventsErrorMessage;
};

} // namespace something::controllers
