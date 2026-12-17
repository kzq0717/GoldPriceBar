#include "ChartWindow.h"
#include "goldsdk/forecast.hpp"
#include <vector>
#include "AppSettings.h"
#include "ExtremeDatabase.h"
#include "Logger.h"
#include "ForecastTracker.h"
#include "HistoryCache.h"
#include "TradingSession.h"
#include "EventCalendar.h"
#include "ForecastService.h"
#include "SentimentService.h"

namespace {
goldsdk::TrendBias parseBiasStr(const QString& label) {
    if (label == QStringLiteral("强多")) return goldsdk::TrendBias::StrongBull;
    if (label == QStringLiteral("偏多")) return goldsdk::TrendBias::MildBull;
    if (label == QStringLiteral("偏空")) return goldsdk::TrendBias::MildBear;
    if (label == QStringLiteral("强空")) return goldsdk::TrendBias::StrongBear;
    return goldsdk::TrendBias::Range;
}
} // namespace
#include "PriceService.h"


#include <QBrush>
#include <QCloseEvent>
#include <QDateTime>
#include <QDate>
#include <QFrame>
#include <QSizePolicy>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QJsonObject>
#include <QLabel>
#include <QComboBox>
#include <QDateEdit>
#include <QSet>
#include <QList>
#include <algorithm>
#include <QToolButton>
#include <QListWidget>
#include <QListWidgetItem>
#include <QAbstractItemView>
#include <QMenu>
#include <QAction>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QPushButton>
#include <QMessageBox>
#include <QStringConverter>
#include <QMouseEvent>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPen>
#include <QResizeEvent>
#include <QShowEvent>
#include <QGraphicsLineItem>
#include <QGraphicsEllipseItem>
#include <QGraphicsSimpleTextItem>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtCharts/QAbstractSeries>
#include <QtCharts/QChart>
#include <QtCharts/QChartView>
#include <QtCharts/QDateTimeAxis>
#include <QtCharts/QLineSeries>
#include <QtCharts/QScatterSeries>
#include <QtCharts/QValueAxis>
#include <QtMath>
#include <algorithm>


ChartWindow::ChartWindow(QWidget *parent) : QWidget(parent) {
  Logger::info(QStringLiteral("ChartWindow ctor begin"));
  setWindowTitle(tr("今日分时曲线"));
  setMinimumSize(760, 440);
  resize(920, 520);
  setWindowFlags(Qt::Window);

  Logger::info(QStringLiteral("ChartWindow: create NAM"));
  m_network = new QNetworkAccessManager(this);
  Logger::info(QStringLiteral("ChartWindow: setupChart"));
  setupChart();
  Logger::info(QStringLiteral("ChartWindow: setupChart done"));
  connect(&AppSettings::instance(), &AppSettings::settingsChanged, this,
          [this]() {
            applyChartTheme();
            if (isVisible() && !m_plotPoints.isEmpty()) {
              updateMovingAverages();
  updateYesterdayOverlay();
              if (isIntradayMode())
                updateForecast();
            }
          });
  connect(&ForecastService::instance(), &ForecastService::forecastUpdated, this,
          &ChartWindow::onForecastServiceUpdated);
  m_lastRedraw.invalidate();

  m_smoothTimer = new QTimer(this);
  m_smoothTimer->setInterval(33); // ~30fps 平滑插值
  connect(m_smoothTimer, &QTimer::timeout, this, &ChartWindow::onSmoothTick);

  m_clockTimer = new QTimer(this);
  m_clockTimer->setInterval(1000);
  connect(m_clockTimer, &QTimer::timeout, this, &ChartWindow::updateClockAndAdvice);

  m_pulseTimer = new QTimer(this);
  m_pulseTimer->setInterval(450);
  connect(m_pulseTimer, &QTimer::timeout, this, &ChartWindow::onPulseTick);
  Logger::info(QStringLiteral("ChartWindow ctor end"));
}

QString ChartWindow::currentTypeCode() const
{
    return AppSettings::instance().dataSource().trimmed().isEmpty()
               ? QStringLiteral("zs")
               : (AppSettings::instance().dataSource() == QStringLiteral("xau")
                      ? QStringLiteral("gj")
                      : AppSettings::instance().dataSource().trimmed().toLower());
}


void ChartWindow::setupChart() {
  m_series = new QLineSeries(this);
  m_series->setName(tr("实际"));
  m_series->setPointsVisible(false);
  QPen pen(QColor(0, 82, 217));
  pen.setWidth(2);
  m_series->setPen(pen);

  m_ma5Series = new QLineSeries(this);
  m_ma5Series->setName(tr("MA5"));
  m_ma5Series->setPointsVisible(false);
  QPen ma5(QColor(61, 214, 140));
  ma5.setWidth(2);
  m_ma5Series->setPen(ma5);
  m_ma5Series->setVisible(false);

  m_ma10Series = new QLineSeries(this);
  m_ma10Series->setName(tr("MA10"));
  m_ma10Series->setPointsVisible(false);
  QPen ma10(QColor(255, 193, 7));
  ma10.setWidth(2);
  m_ma10Series->setPen(ma10);
  m_ma10Series->setVisible(false);

  m_ma20Series = new QLineSeries(this);
  m_ma20Series->setName(tr("MA20"));
  m_ma20Series->setPointsVisible(false);
  QPen ma20(QColor(167, 139, 250));
  ma20.setWidth(2);
  m_ma20Series->setPen(ma20);
  m_ma20Series->setVisible(false);

  m_yesterdaySeries = new QLineSeries(this);
  m_yesterdaySeries->setName(tr("昨日"));
  m_yesterdaySeries->setPointsVisible(false);
  QPen yPen(QColor(150, 150, 150));
  yPen.setWidth(1);
  yPen.setStyle(Qt::DotLine);
  m_yesterdaySeries->setPen(yPen);

  m_day2Series = new QLineSeries(this);
  m_day2Series->setName(tr("前日"));
  m_day2Series->setPointsVisible(false);
  m_day2Series->setVisible(false);

  m_day3Series = new QLineSeries(this);
  m_day3Series->setName(tr("4日前"));
  m_day3Series->setPointsVisible(false);
  m_day3Series->setVisible(false);

  m_day4Series = new QLineSeries(this);
  m_day4Series->setName(tr("5日前"));
  m_day4Series->setPointsVisible(false);
  m_day4Series->setVisible(false);

  // 未来 2 分钟预测：虚线
  m_forecastSeries = new QLineSeries(this);
  m_forecastSeries->setName(tr("预测最高"));
  m_forecastSeries->setPointsVisible(false);
  QPen dashPen(QColor(255, 128, 128));
  dashPen.setWidth(2);
  dashPen.setStyle(Qt::DashLine);
  m_forecastSeries->setPen(dashPen);

  m_forecastLowSeries = new QLineSeries(this);
  m_forecastLowSeries->setName(tr("预测最低"));
  m_forecastLowSeries->setPointsVisible(false);
  QPen dashLow(QColor(46, 204, 113));
  dashLow.setStyle(Qt::DashLine);
  dashLow.setWidth(2);
  m_forecastLowSeries->setPen(dashLow);

  // 斐波那契 0.50 与 0.618 黄金口袋参考线：水平虚线（初始隐藏，检测到主波段时自动激活）
  m_fib50Series = new QLineSeries(this);
  m_fib50Series->setName(tr("Fib 0.50 回调位"));
  m_fib50Series->setPointsVisible(false);
  m_fib50Series->setVisible(false);
  QPen fib50Pen(QColor(250, 173, 20));
  fib50Pen.setStyle(Qt::DashLine);
  fib50Pen.setWidth(2);
  m_fib50Series->setPen(fib50Pen);

  m_fib618Series = new QLineSeries(this);
  m_fib618Series->setName(tr("Fib 0.618 黄金口袋"));
  m_fib618Series->setPointsVisible(false);
  m_fib618Series->setVisible(false);
  QPen fib618Pen(QColor(82, 196, 26));
  fib618Pen.setStyle(Qt::DashLine);
  fib618Pen.setWidth(2);
  m_fib618Series->setPen(fib618Pen);

  // 当前点：红色呼吸光点（带高亮白色描边）
  m_currentSeries = new QScatterSeries(this);
  m_currentSeries->setName(tr("当前"));
  m_currentSeries->setMarkerShape(QScatterSeries::MarkerShapeCircle);
  m_currentSeries->setMarkerSize(10);
  m_currentSeries->setColor(QColor(255, 77, 79));
  m_currentSeries->setBorderColor(QColor(255, 255, 255));

  m_highSeries = new QScatterSeries(this);
  m_highSeries->setMarkerSize(6);
  m_highSeries->setColor(QColor(231, 76, 60));
  m_highSeries->setBorderColor(QColor(192, 57, 43));

  m_lowSeries = new QScatterSeries(this);
  m_lowSeries->setMarkerSize(6);
  m_lowSeries->setColor(QColor(39, 174, 96));
  m_lowSeries->setBorderColor(QColor(30, 132, 73));

  m_chart = new QChart();
  m_chart->addSeries(m_series);
  m_chart->addSeries(m_ma5Series);
  m_chart->addSeries(m_ma10Series);
  m_chart->addSeries(m_ma20Series);
  m_chart->addSeries(m_yesterdaySeries);
  m_chart->addSeries(m_day2Series);
  m_chart->addSeries(m_day3Series);
  m_chart->addSeries(m_day4Series);
  m_chart->addSeries(m_forecastSeries);
  m_chart->addSeries(m_forecastLowSeries);
  m_chart->addSeries(m_fib50Series);
  m_chart->addSeries(m_fib618Series);
  m_chart->addSeries(m_highSeries);
  m_chart->addSeries(m_lowSeries);
  m_chart->addSeries(m_currentSeries);
  m_chart->setTitle(tr("今日分时走势"));
  m_chart->legend()->setVisible(true);
  m_chart->legend()->setAlignment(Qt::AlignBottom);
  m_chart->setAnimationOptions(QChart::NoAnimation);
  m_chart->setBackgroundBrush(QBrush(QColor(255, 255, 255)));
  m_chart->setPlotAreaBackgroundVisible(true);
  m_chart->setPlotAreaBackgroundBrush(QBrush(QColor(248, 249, 250)));

  m_axisX = new QDateTimeAxis(this);
  m_axisX->setFormat("HH:mm");
  m_axisX->setTitleText(tr("时间"));
  m_axisX->setLabelsColor(QColor(92, 107, 119));
  m_chart->addAxis(m_axisX, Qt::AlignBottom);

  m_axisY = new QValueAxis(this);
  m_axisY->setLabelFormat("%.2f");
  m_axisY->setTitleText(tr("价格"));
  m_axisY->setLabelsColor(QColor(92, 107, 119));
  m_chart->addAxis(m_axisY, Qt::AlignLeft);

  const QList<QAbstractSeries*> seriesList = {
      m_series, m_ma5Series, m_ma10Series, m_ma20Series,
      m_yesterdaySeries, m_day2Series, m_day3Series, m_day4Series,
      m_forecastSeries, m_forecastLowSeries, m_fib50Series, m_fib618Series,
      m_currentSeries, m_highSeries, m_lowSeries};
  for (QAbstractSeries *s : seriesList) {
    if (!s)
      continue;
    if (!s->attachedAxes().contains(m_axisX))
      s->attachAxis(m_axisX);
    if (!s->attachedAxes().contains(m_axisY))
      s->attachAxis(m_axisY);
  }

  m_chartView = new QChartView(m_chart, this);
  m_chartView->setRenderHint(QPainter::Antialiasing);
  m_chartView->setMouseTracking(true);
  m_chartView->viewport()->setMouseTracking(true);
  m_chartView->viewport()->installEventFilter(this);
  m_chartView->installEventFilter(this);

  m_tipLabel = new QLabel(m_chartView);
  m_tipLabel->setStyleSheet(
      "QLabel{background-color:rgba(33,37,41,230);color:#fff;border:1px solid "
      "#666;"
      "border-radius:4px;padding:5px 9px;font-size:12px;}");
  m_tipLabel->hide();

  // 十字光标线：垂直横轴竖线、垂直竖轴横线与曲线吸附高亮圆点
  m_crosshairVLine = new QGraphicsLineItem(m_chart);
  m_crosshairVLine->setZValue(25);
  m_crosshairVLine->setEnabled(false);
  m_crosshairVLine->setAcceptedMouseButtons(Qt::NoButton);
  m_crosshairVLine->hide();

  m_crosshairHLine = new QGraphicsLineItem(m_chart);
  m_crosshairHLine->setZValue(25);
  m_crosshairHLine->setEnabled(false);
  m_crosshairHLine->setAcceptedMouseButtons(Qt::NoButton);
  m_crosshairHLine->hide();

  m_crosshairDot = new QGraphicsEllipseItem(-3.0, -3.0, 6.0, 6.0, m_chart);
  m_crosshairDot->setZValue(26);
  m_crosshairDot->setEnabled(false);
  m_crosshairDot->setAcceptedMouseButtons(Qt::NoButton);
  m_crosshairDot->hide();

  // —— 顶部现代工具栏：左周期 | 中均线胶囊 | 右导出 ——
  m_toolbar = new QFrame(this);
  m_toolbar->setObjectName(QStringLiteral("chartToolbar"));
  m_toolbar->setFixedHeight(48);
  m_toolbar->setStyleSheet(
      "QFrame#chartToolbar{"
      "  background:#161b27;"
      "  border:1px solid #2a3347;"
      "  border-radius:12px;"
      "}"
      "QFrame#chartToolbar QLabel#tbHint{"
      "  color:#6b778c;font-size:11px;font-weight:500;"
      "}"
      "QFrame#chartToolbar QComboBox{"
      "  background:#1c2433;color:#e8eaed;"
      "  border:1px solid #2f3a4f;border-radius:8px;"
      "  padding:4px 8px;min-height:28px;max-width:115px;"
      "  font-size:12px;"
      "}"
      "QFrame#chartToolbar QComboBox:hover{border-color:#5b8def;}"
      "QFrame#chartToolbar QComboBox::drop-down{border:none;width:18px;}"
      "QFrame#chartToolbar QComboBox QAbstractItemView{"
      "  background:#1c2433;color:#e8eaed;border:1px solid #2f3a4f;"
      "  selection-background-color:#2a4a7a;"
      "}"
      "QFrame#chartToolbar QDateEdit{"
      "  background:#1c2433;color:#e8eaed;"
      "  border:1px solid #2f3a4f;border-radius:8px;"
      "  padding:3px 6px;min-height:28px;max-width:118px;"
      "  font-size:12px;"
      "}"
      "QFrame#chartToolbar QDateEdit:disabled{"
      "  color:#5c6b77;background:#141922;border-color:#252c3a;"
      "}"
      "QFrame#chartToolbar QDateEdit:hover:!disabled{border-color:#5b8def;}"
      "QFrame#chartToolbar QDateEdit::drop-down{border:none;width:18px;}"
      "QFrame#chartToolbar QPushButton#periodQuery{"
      "  background:#1a3a5c;color:#7eb6ff;"
      "  border:1px solid #5b8def;border-radius:8px;"
      "  padding:4px 12px;min-height:28px;font-size:12px;font-weight:600;"
      "}"
      "QFrame#chartToolbar QPushButton#periodQuery:hover{background:#234a72;}"
      "QFrame#chartToolbar QPushButton#periodQuery:disabled{"
      "  background:#141922;color:#5c6b77;border-color:#252c3a;"
      "}"
      "QFrame#chartToolbar QToolButton#maPill{"
      "  background:#1c2433;color:#9aa8bc;"
      "  border:1px solid #2f3a4f;border-radius:14px;"
      "  padding:4px 12px;min-height:28px;font-size:12px;font-weight:600;"
      "}"
      "QFrame#chartToolbar QToolButton#maPill:hover{"
      "  border-color:#5b8def;color:#e8eaed;"
      "}"
      "QFrame#chartToolbar QToolButton#maPill:checked{"
      "  background:#1a3a5c;color:#7eb6ff;border-color:#5b8def;"
      "}"
      "QFrame#chartToolbar QPushButton#exportCsv{"
      "  background:transparent;color:#9aa8bc;"
      "  border:1px solid #2f3a4f;border-radius:8px;"
      "  padding:4px 14px;min-height:28px;font-size:12px;"
      "}"
      "QFrame#chartToolbar QPushButton#exportCsv:hover{"
      "  background:#1c2433;color:#e8eaed;border-color:#5b8def;"
      "}"
      "QFrame#chartToolbar QPushButton#zoomBtn{"
      "  background:#1c2433;color:#9aa8bc;"
      "  border:1px solid #2f3a4f;border-radius:8px;"
      "  padding:3px 8px;min-height:28px;font-size:12px;font-weight:600;"
      "}"
      "QFrame#chartToolbar QPushButton#zoomBtn:hover{"
      "  background:#243044;color:#e8eaed;border-color:#5b8def;"
      "}"
      "QFrame#chartToolbar QPushButton#zoomBtn:pressed{"
      "  background:#1a3a5c;color:#7eb6ff;"
      "}");

  auto *tb = new QHBoxLayout(m_toolbar);
  tb->setContentsMargins(12, 6, 12, 6);
  tb->setSpacing(10);

  auto *periodHint = new QLabel(tr("周期"), m_toolbar);
  periodHint->setObjectName(QStringLiteral("tbHint"));
  m_periodCombo = new QComboBox(m_toolbar);
  m_periodCombo->setFixedWidth(106);
  m_periodCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  m_periodCombo->addItem(tr("今日分时"), 0);
  m_periodCombo->addItem(tr("近3日分时"), 3);
  m_periodCombo->addItem(tr("近5日分时"), 5);
  m_periodCombo->addItem(tr("按日期"), 1);
  m_periodCombo->setCurrentIndex(0);
  connect(m_periodCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &ChartWindow::onPeriodChanged);

  m_spanCombo = new QComboBox(m_toolbar);
  m_spanCombo->setFixedWidth(94);
  m_spanCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  m_spanCombo->addItem(tr("近 2 小时"), 2);
  m_spanCombo->addItem(tr("近 4 小时"), 4);
  m_spanCombo->addItem(tr("近 6 小时"), 6);
  m_spanCombo->addItem(tr("近 12 小时"), 12);
  m_spanCombo->addItem(tr("今日全量"), 0);
  m_spanCombo->setCurrentIndex(1); // 默认近 4 小时，舒展平滑不陡峭
  m_spanCombo->setToolTip(tr("切换分时横轴时间跨度（缩短跨度可避免全天数据水平挤压导致曲线过于陡峭；支持滚轮缩放与左键拖拽平移）"));
  connect(m_spanCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, [this](int) {
            if (!m_spanCombo) return;
            m_intradaySpanHours = m_spanCombo->currentData().toInt();
            m_userZoomedX = false;
            if (isIntradayMode() && !m_plotPoints.isEmpty()) {
              applyIntradaySpanRange();
            }
          });

  m_dateFromEdit = new QDateEdit(QDate::currentDate(), m_toolbar);
  m_dateToEdit = new QDateEdit(QDate::currentDate(), m_toolbar);
  for (QDateEdit* de : {m_dateFromEdit, m_dateToEdit}) {
    de->setCalendarPopup(true);
    de->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    de->setMinimumDate(QDate(2015, 1, 1));
    de->setMaximumDate(QDate::currentDate());
    de->setFixedWidth(116);
    de->setEnabled(false);
  }
  connect(m_dateFromEdit, &QDateEdit::dateChanged, this, [this](QDate d) {
    if (m_dateToEdit && m_dateToEdit->date() < d)
      m_dateToEdit->setDate(d);
  });
  connect(m_dateToEdit, &QDateEdit::dateChanged, this, [this](QDate d) {
    if (m_dateFromEdit && m_dateFromEdit->date() > d)
      m_dateFromEdit->setDate(d);
  });
  m_queryPeriodBtn = new QPushButton(tr("查询"), m_toolbar);
  m_queryPeriodBtn->setObjectName(QStringLiteral("periodQuery"));
  m_queryPeriodBtn->setCursor(Qt::PointingHandCursor);
  m_queryPeriodBtn->setEnabled(false);
  m_queryPeriodBtn->setToolTip(tr("起止至少 1 天：同一天显示分时；跨天显示日线收盘"));
  connect(m_queryPeriodBtn, &QPushButton::clicked, this, &ChartWindow::applyPeriodSelection);

  // 均线：胶囊式可勾选按钮（替代下拉菜单）
  auto makeMaPill = [this](const QString& text, QAction** actionOut) {
    auto* btn = new QToolButton(m_toolbar);
    btn->setObjectName(QStringLiteral("maPill"));
    btn->setText(text);
    btn->setCheckable(true);
    btn->setChecked(false);
    btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    btn->setCursor(Qt::PointingHandCursor);
    auto* act = new QAction(text, this);
    act->setCheckable(true);
    act->setChecked(false);
    connect(btn, &QToolButton::toggled, act, &QAction::setChecked);
    connect(act, &QAction::toggled, btn, &QToolButton::setChecked);
    connect(act, &QAction::toggled, this, &ChartWindow::onMaOptionChanged);
    *actionOut = act;
    return btn;
  };
  m_ma5Btn = makeMaPill(tr("MA5"), &m_ma5Action);
  m_ma10Btn = makeMaPill(tr("MA10"), &m_ma10Action);
  m_ma20Btn = makeMaPill(tr("MA20"), &m_ma20Action);
  m_ma5Btn->setToolTip(tr("5日均线（日线或分时滚动）"));
  m_ma10Btn->setToolTip(tr("10日均线"));
  m_ma20Btn->setToolTip(tr("20日均线"));
  m_maMenuBtn = nullptr; // 旧下拉不再使用

  auto *maHint = new QLabel(tr("均线"), m_toolbar);
  maHint->setObjectName(QStringLiteral("tbHint"));
  auto *maGroup = new QHBoxLayout();
  maGroup->setSpacing(6);
  maGroup->setContentsMargins(0, 0, 0, 0);
  maGroup->addWidget(m_ma5Btn);
  maGroup->addWidget(m_ma10Btn);
  maGroup->addWidget(m_ma20Btn);

  m_exportCsvBtn = new QPushButton(tr("导出 CSV"), m_toolbar);
  m_exportCsvBtn->setObjectName(QStringLiteral("exportCsv"));
  m_exportCsvBtn->setCursor(Qt::PointingHandCursor);
  m_exportCsvBtn->setToolTip(tr("导出当前曲线点到 CSV 文件"));
  connect(m_exportCsvBtn, &QPushButton::clicked, this, &ChartWindow::onExportCsv);

  tb->addWidget(periodHint);
  tb->addWidget(m_periodCombo);
  tb->addWidget(m_spanCombo);
  tb->addWidget(m_dateFromEdit);
  auto *dash = new QLabel(QStringLiteral("—"), m_toolbar);
  dash->setObjectName(QStringLiteral("tbHint"));
  tb->addWidget(dash);
  tb->addWidget(m_dateToEdit);
  tb->addWidget(m_queryPeriodBtn);
  tb->addSpacing(8);
  auto *vdiv1 = new QFrame(m_toolbar);
  vdiv1->setFrameShape(QFrame::VLine);
  vdiv1->setStyleSheet("color:#2a3347;max-width:1px;background:#2a3347;");
  tb->addWidget(vdiv1);
  tb->addWidget(maHint);
  tb->addLayout(maGroup);

  auto *vdiv2 = new QFrame(m_toolbar);
  vdiv2->setFrameShape(QFrame::VLine);
  vdiv2->setStyleSheet("color:#2a3347;max-width:1px;background:#2a3347;");
  tb->addWidget(vdiv2);

  m_tbFeeLabel = new QLabel(m_toolbar);
  m_tbFeeLabel->setObjectName(QStringLiteral("tbFeeLabel"));
  m_tbFeeLabel->setStyleSheet(
      "QLabel#tbFeeLabel{"
      "  background:#1a1d24;"
      "  color:#8c9ba5;"
      "  border:1px solid #2a3347;"
      "  border-radius:8px;"
      "  padding:4px 10px;"
      "  font-size:12px;"
      "  font-weight:600;"
      "}"
      "QLabel#tbFeeLabel:hover{"
      "  background:#232731;"
      "  border-color:#3e4a61;"
      "  color:#a5b5c3;"
      "}");
  m_tbFeeLabel->setCursor(Qt::PointingHandCursor);
  m_tbFeeLabel->setText(tr("🎯 策略提示: 正在计算…"));
  tb->addWidget(m_tbFeeLabel);

  tb->addStretch(1);
  tb->addWidget(m_exportCsvBtn);

  // 主布局：上工具栏 + 曲线 + 右侧信息栏
  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(8, 8, 8, 8);
  root->setSpacing(8);
  root->addWidget(m_toolbar);

  auto *body = new QHBoxLayout();
  body->setSpacing(8);
  body->setContentsMargins(0, 0, 0, 0);
  // 左右等高：子控件垂直方向默认拉伸至行高
  body->setAlignment(Qt::AlignVCenter);

  m_chartView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  body->addWidget(m_chartView, 1);

  m_sidePanel = new QFrame(this);
  m_sidePanel->setFixedWidth(270);
  m_sidePanel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
  m_sidePanel->setMinimumHeight(0);
  m_sidePanel->setStyleSheet(
      "QFrame#sidePanel{"
      "  background:#12161f;"
      "  border:1px solid #2a3347;"
      "  border-radius:12px;"
      "}"
      "QLabel{background:transparent;}");
  m_sidePanel->setObjectName(QStringLiteral("sidePanel"));
  auto *sideLay = new QVBoxLayout(m_sidePanel);
  sideLay->setContentsMargins(10, 10, 10, 10);
  sideLay->setSpacing(6);

  // 顶栏：时间 + 交易时段
  auto *head = new QHBoxLayout();
  head->setSpacing(6);
  head->setContentsMargins(0, 0, 0, 0);
  m_sideClockLabel = new QLabel(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")), m_sidePanel);
  m_sideClockLabel->setStyleSheet(
      "color:#5b8def;font-size:13px;font-weight:600;font-family:Consolas,monospace;");
  m_sideClockLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  m_sideSessionLabel = new QLabel(tr("—"), m_sidePanel);
  m_sideSessionLabel->setStyleSheet(
      "color:#a8b3c7;font-size:11px;padding:2px 8px;"
      "background:#1c2433;border-radius:8px;");
  m_sideSessionLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  head->addWidget(m_sideClockLabel, 1);
  head->addWidget(m_sideSessionLabel, 0);
  sideLay->addLayout(head);

  // 趋势状态 + 命中率（类似 趋势: 状态 | 命中: 85%）
  auto *statRow = new QHBoxLayout();
  statRow->setSpacing(0);
  statRow->setContentsMargins(0, 0, 0, 0);

  auto *trendBox = new QHBoxLayout();
  trendBox->setSpacing(4);
  trendBox->setContentsMargins(0, 0, 0, 0);
  trendBox->setAlignment(Qt::AlignCenter);
  auto *tTitle = new QLabel(tr("趋势:"), m_sidePanel);
  tTitle->setStyleSheet("color:#8592a6;font-size:11px;");
  m_sideTrendLabel = new QLabel(tr("—"), m_sidePanel);
  m_sideTrendLabel->setStyleSheet("color:#e8eaed;font-size:12px;font-weight:600;");
  trendBox->addWidget(tTitle);
  trendBox->addWidget(m_sideTrendLabel);

  auto *statDivider = new QLabel(QStringLiteral("|"), m_sidePanel);
  statDivider->setStyleSheet("color:#3a4659;font-size:12px;font-weight:normal;");
  statDivider->setAlignment(Qt::AlignCenter);
  statDivider->setFixedWidth(16);

  auto *hitBox = new QHBoxLayout();
  hitBox->setSpacing(4);
  hitBox->setContentsMargins(0, 0, 0, 0);
  hitBox->setAlignment(Qt::AlignCenter);
  auto *hitTitle = new QLabel(tr("命中:"), m_sidePanel);
  hitTitle->setStyleSheet("color:#8592a6;font-size:11px;");
  m_sideHitRateLabel = new QLabel(tr("--"), m_sidePanel);
  m_sideHitRateLabel->setStyleSheet("color:#7eb6ff;font-size:12px;font-weight:600;");
  hitBox->addWidget(hitTitle);
  hitBox->addWidget(m_sideHitRateLabel);

  statRow->addLayout(trendBox, 1);
  statRow->addWidget(statDivider, 0);
  statRow->addLayout(hitBox, 1);
  sideLay->addLayout(statRow);

  auto *patCard = new QFrame(m_sidePanel);
  patCard->setObjectName(QStringLiteral("patternCard"));
  patCard->setStyleSheet(
      "QFrame#patternCard{"
      "  background:#161c29;border:1px solid #283347;border-radius:8px;"
      "  padding:5px 8px;"
      "}");
  auto *patLay = new QVBoxLayout(patCard);
  patLay->setContentsMargins(0, 0, 0, 0);
  patLay->setSpacing(3);

  auto *patHeader = new QHBoxLayout();
  patHeader->setSpacing(4);
  patHeader->setContentsMargins(0, 0, 0, 0);
  auto *patTitle = new QLabel(tr("📐 走势形态:"), patCard);
  patTitle->setStyleSheet("color:#8592a6;font-size:11px;font-weight:600;");
  m_sidePatternLabel = new QLabel(tr("分析中…"), patCard);
  m_sidePatternLabel->setStyleSheet("color:#ffd591;font-size:12px;font-weight:bold;");
  patHeader->addWidget(patTitle);
  patHeader->addWidget(m_sidePatternLabel);
  patHeader->addStretch(1);
  patLay->addLayout(patHeader);

  m_sidePatternStrategyLabel = new QLabel(tr("正在识别走势形态与策略…"), patCard);
  m_sidePatternStrategyLabel->setStyleSheet("color:#9aa8bc;font-size:11px;line-height:14px;");
  m_sidePatternStrategyLabel->setWordWrap(true);
  patLay->addWidget(m_sidePatternStrategyLabel);

  sideLay->addWidget(patCard);

  auto sep = [m_sidePanel = m_sidePanel]() {
    auto *line = new QFrame(m_sidePanel);
    line->setFrameShape(QFrame::HLine);
    line->setStyleSheet("color:#2a3347;max-height:1px;background:#2a3347;");
    return line;
  };
  sideLay->addWidget(sep());

  // 行情实况：现价大字居中，今高 | 今低 居中并列
  auto *curRow = new QHBoxLayout();
  curRow->setSpacing(6);
  curRow->setContentsMargins(0, 2, 0, 2);
  curRow->setAlignment(Qt::AlignCenter);
  auto *curTitle = new QLabel(tr("现价:"), m_sidePanel);
  curTitle->setStyleSheet("color:#8592a6;font-size:12px;font-weight:600;");
  m_sideCurrentLabel = new QLabel(QStringLiteral("--.--"), m_sidePanel);
  m_sideCurrentLabel->setStyleSheet("color:#ffffff;font-size:18px;font-weight:700;font-family:Consolas,monospace;");
  m_sideCurrentLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  curRow->addWidget(curTitle);
  curRow->addWidget(m_sideCurrentLabel);
  sideLay->addLayout(curRow);

  m_sideFeeLabel = new QLabel(m_sidePanel);
  m_sideFeeLabel->setObjectName(QStringLiteral("sideFeeLabel"));
  m_sideFeeLabel->setStyleSheet(
      "QLabel#sideFeeLabel{"
      "  color:#faad14;font-size:11px;font-weight:500;"
      "  background:#1a1712;border:1px solid #433010;border-radius:6px;"
      "  padding:2px 6px;margin:1px 0px 3px 0px;"
      "}");
  m_sideFeeLabel->setAlignment(Qt::AlignCenter);
  m_sideFeeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  m_sideFeeLabel->setText(tr("卖出手续费: --/g (0.4%)"));
  sideLay->addWidget(m_sideFeeLabel);

  auto *hlRow = new QHBoxLayout();
  hlRow->setSpacing(0);
  hlRow->setContentsMargins(0, 2, 0, 2);

  auto *highBox = new QHBoxLayout();
  highBox->setSpacing(4);
  highBox->setContentsMargins(0, 0, 0, 0);
  highBox->setAlignment(Qt::AlignCenter);
  auto *hTitle = new QLabel(tr("今高:"), m_sidePanel);
  hTitle->setStyleSheet("color:#8592a6;font-size:11px;font-weight:500;");
  m_sideHighLabel = new QLabel(QStringLiteral("--.--"), m_sidePanel);
  m_sideHighLabel->setStyleSheet("color:#f07178;font-size:13px;font-weight:600;font-family:Consolas,monospace;");
  m_sideHighLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  highBox->addWidget(hTitle);
  highBox->addWidget(m_sideHighLabel);

  auto *hlDivider = new QLabel(QStringLiteral("|"), m_sidePanel);
  hlDivider->setStyleSheet("color:#3a4659;font-size:12px;font-weight:normal;");
  hlDivider->setAlignment(Qt::AlignCenter);
  hlDivider->setFixedWidth(16);

  auto *lowBox = new QHBoxLayout();
  lowBox->setSpacing(4);
  lowBox->setContentsMargins(0, 0, 0, 0);
  lowBox->setAlignment(Qt::AlignCenter);
  auto *lTitle = new QLabel(tr("今低:"), m_sidePanel);
  lTitle->setStyleSheet("color:#8592a6;font-size:11px;font-weight:500;");
  m_sideLowLabel = new QLabel(QStringLiteral("--.--"), m_sidePanel);
  m_sideLowLabel->setStyleSheet("color:#7fd99a;font-size:13px;font-weight:600;font-family:Consolas,monospace;");
  m_sideLowLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  lowBox->addWidget(lTitle);
  lowBox->addWidget(m_sideLowLabel);

  hlRow->addLayout(highBox, 1);
  hlRow->addWidget(hlDivider, 0);
  hlRow->addLayout(lowBox, 1);
  sideLay->addLayout(hlRow);

  sideLay->addWidget(sep());

  // AI 极值预测专属深色卡片
  m_sideForecastCard = new QFrame(m_sidePanel);
  m_sideForecastCard->setObjectName(QStringLiteral("forecastCard"));
  m_sideForecastCard->setStyleSheet(
      "QFrame#forecastCard{"
      "  background:#151a26;"
      "  border:1px solid #28374d;"
      "  border-radius:8px;"
      "}");
  auto *cardLay = new QVBoxLayout(m_sideForecastCard);
  cardLay->setContentsMargins(8, 8, 8, 8);
  cardLay->setSpacing(6);

  // Card Header: 标签 + 算法模型标识
  auto *cardHead = new QHBoxLayout();
  cardHead->setSpacing(4);
  cardHead->setContentsMargins(0, 0, 0, 0);
  auto *aiTitle = new QLabel(tr("🤖 AI 极值推演"), m_sideForecastCard);
  aiTitle->setStyleSheet("color:#7eb6ff;font-size:11px;font-weight:600;");
  m_sideModeLabel = new QLabel(tr("本地推演"), m_sideForecastCard);
  m_sideModeLabel->setStyleSheet(
      "color:#8b9bb4;font-size:10px;padding:1px 6px;"
      "background:#1e2638;border-radius:4px;border:1px solid #2f3d54;");
  m_sideModeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  cardHead->addWidget(aiTitle, 1);
  cardHead->addWidget(m_sideModeLabel, 0);
  cardLay->addLayout(cardHead);

  // 预高与预低并排居中：🔺预高: 价格 | 🔻预低: 价格
  auto *predHlRow = new QHBoxLayout();
  predHlRow->setSpacing(0);
  predHlRow->setContentsMargins(0, 2, 0, 2);

  auto *predHBox = new QHBoxLayout();
  predHBox->setSpacing(4);
  predHBox->setContentsMargins(0, 0, 0, 0);
  predHBox->setAlignment(Qt::AlignCenter);
  auto *phTitle = new QLabel(tr("🔺预高:"), m_sideForecastCard);
  phTitle->setStyleSheet("color:#ffa08a;font-size:11px;font-weight:600;");
  m_sidePredictHighLabel = new QLabel(QStringLiteral("--.--"), m_sideForecastCard);
  m_sidePredictHighLabel->setStyleSheet("color:#ff8b7a;font-size:13px;font-weight:bold;font-family:Consolas,monospace;");
  m_sidePredictHighLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  predHBox->addWidget(phTitle);
  predHBox->addWidget(m_sidePredictHighLabel);

  auto *predDivider = new QLabel(QStringLiteral("|"), m_sideForecastCard);
  predDivider->setStyleSheet("color:#3a4659;font-size:12px;font-weight:normal;");
  predDivider->setAlignment(Qt::AlignCenter);
  predDivider->setFixedWidth(16);

  auto *predLBox = new QHBoxLayout();
  predLBox->setSpacing(4);
  predLBox->setContentsMargins(0, 0, 0, 0);
  predLBox->setAlignment(Qt::AlignCenter);
  auto *plTitle = new QLabel(tr("🔻预低:"), m_sideForecastCard);
  plTitle->setStyleSheet("color:#80e0a0;font-size:11px;font-weight:600;");
  m_sidePredictLowLabel = new QLabel(QStringLiteral("--.--"), m_sideForecastCard);
  m_sidePredictLowLabel->setStyleSheet("color:#6bcb8a;font-size:13px;font-weight:bold;font-family:Consolas,monospace;");
  m_sidePredictLowLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  predLBox->addWidget(plTitle);
  predLBox->addWidget(m_sidePredictLowLabel);

  predHlRow->addLayout(predHBox, 1);
  predHlRow->addWidget(predDivider, 0);
  predHlRow->addLayout(predLBox, 1);
  cardLay->addLayout(predHlRow);

  m_sidePredictLabel = m_sidePredictHighLabel;

  // 极值时段：两行清晰对齐，左紧贴标签，右自然排版
  auto makeWindowRow = [this](const QString &titleText, const QString &colorHex, QLabel **valOut) {
    auto *row = new QHBoxLayout();
    row->setSpacing(6);
    row->setContentsMargins(0, 0, 0, 0);
    auto *t = new QLabel(titleText + QStringLiteral(":"), m_sideForecastCard);
    t->setStyleSheet("color:#8592a6;font-size:11px;font-weight:500;");
    t->setFixedWidth(56);
    auto *v = new QLabel(QStringLiteral("—"), m_sideForecastCard);
    v->setStyleSheet(QStringLiteral(
        "color:%1;font-size:11px;font-weight:600;"
        "font-family:'Segoe UI','Microsoft YaHei UI',sans-serif;").arg(colorHex));
    v->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    v->setWordWrap(true);
    v->setTextInteractionFlags(Qt::TextSelectableByMouse);
    row->addWidget(t, 0);
    row->addWidget(v, 1);
    *valOut = v;
    return row;
  };

  cardLay->addLayout(makeWindowRow(tr("高点时段"), "#ffa08a", &m_sidePredictHighTimeLabel));
  cardLay->addLayout(makeWindowRow(tr("低点时段"), "#80e0a0", &m_sidePredictLowTimeLabel));

  // 关键催化：圆角背景框，支持自动折行与 ToolTip
  auto *catHeader = new QLabel(tr("💡 关键催化"), m_sideForecastCard);
  catHeader->setStyleSheet("color:#faad14;font-size:11px;font-weight:600;margin-top:2px;");
  cardLay->addWidget(catHeader);

  m_sideCatalystLabel = new QLabel(QStringLiteral("—"), m_sideForecastCard);
  m_sideCatalystLabel->setObjectName(QStringLiteral("catalystLabel"));
  m_sideCatalystLabel->setStyleSheet(
      "QLabel#catalystLabel{"
      "  color:#ffe58f;font-size:11px;line-height:1.3;"
      "  background:#1a2233;border:1px solid #2f3d54;border-radius:4px;"
      "  padding:4px 6px;"
      "}");
  m_sideCatalystLabel->setWordWrap(true);
  m_sideCatalystLabel->setMaximumHeight(48);
  m_sideCatalystLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  m_sideCatalystLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  m_sideCatalystLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  cardLay->addWidget(m_sideCatalystLabel);

  sideLay->addWidget(m_sideForecastCard);

  // 今日推演记录列表
  auto *histTitle = new QLabel(tr("今日推演记录"), m_sidePanel);
  histTitle->setStyleSheet("color:#6b778c;font-size:11px;font-weight:600;margin-top:2px;");
  sideLay->addWidget(histTitle);

  m_sideForecastList = new QListWidget(m_sidePanel);
  m_sideForecastList->setObjectName(QStringLiteral("forecastList"));
  m_sideForecastList->setStyleSheet(
      "QListWidget#forecastList{"
      "  background:#0e1219;border:1px solid #2a3347;border-radius:8px;"
      "  color:#c5cddb;font-size:11px;outline:none;"
      "}"
      "QListWidget#forecastList::item{"
      "  padding:5px 6px;border-bottom:1px solid #1a2233;"
      "}"
      "QListWidget#forecastList::item:hover{"
      "  background:#141c2b;"
      "}"
      "QListWidget#forecastList::item:selected{"
      "  background:#1c2a40;color:#e8eaed;"
      "}");
  m_sideForecastList->setWordWrap(true);
  m_sideForecastList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  m_sideForecastList->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  m_sideForecastList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  m_sideForecastList->setSpacing(2);
  m_sideForecastList->setMinimumHeight(90);
  m_sideForecastList->setMaximumHeight(160);
  m_sideForecastList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  m_sideForecastList->setToolTip(
      tr("滚动查看今日极值推演与催化记录；最新在底部"));
  sideLay->addWidget(m_sideForecastList, 1);

  m_sideAdviceLabel = nullptr;
  body->addWidget(m_sidePanel, 0);
  // 强制同一行内垂直方向填满
  body->setStretch(0, 1);
  body->setStretch(1, 0);
  root->addLayout(body, 1);
  applyChartTheme();
  updateFeeDisplay(0.0);
}


void ChartWindow::refreshData() {
  if (isIntradayMode())
    fetchChartFromApi();
  else
    updateMonthSeries();
}

void ChartWindow::onNewPrice(double price, double, const QString &) {
  if (!isVisible())
    return;
  if (!isIntradayMode())
    return;

  m_plotPoints = HistoryCache::instance().todayPoints();
  if (!m_plotPoints.isEmpty() && m_series) {
    const auto &cur = m_plotPoints.last();
    const qint64 x = cur.first.toMSecsSinceEpoch();
    const double y = (price > 0.0) ? price : cur.second;

    // 主曲线：新时间戳才追加，同秒只更新目标价（由平滑定时器插值）
    if (m_series->count() == 0) {
      m_series->append(x, y);
      m_seriesLastIndex = 0;
      m_smoothY = y;
    } else {
      const QPointF last = m_series->at(m_series->count() - 1);
      if (qAbs(last.x() - static_cast<qreal>(x)) < 1.0) {
        m_seriesLastIndex = m_series->count() - 1;
        // 不立刻 replace 到目标价，交给 onSmoothTick
      } else {
        // 先把上一段落到平滑终点，再追加新点（起点用当前平滑价，避免硬跳）
        if (m_seriesLastIndex >= 0 && m_seriesLastIndex < m_series->count()) {
          const QPointF p = m_series->at(m_seriesLastIndex);
          m_series->replace(m_seriesLastIndex,
                            QPointF(p.x(), m_hasMarker ? m_smoothY : p.y()));
        }
        m_series->append(x, m_hasMarker ? m_smoothY : y);
        m_seriesLastIndex = m_series->count() - 1;
      }
    }

    m_targetY = y;
    m_markerXMs = x;
    if (!m_hasMarker) {
      m_smoothY = y;
      m_hasMarker = true;
    }
    if (m_smoothTimer && !m_smoothTimer->isActive())
      m_smoothTimer->start();
    if (m_pulseTimer && !m_pulseTimer->isActive())
      m_pulseTimer->start();
    setCurrentMarker(x, m_smoothY, true);

    if (m_axisX && m_axisY) {
      const QDateTime xt = QDateTime::fromMSecsSinceEpoch(x);
      if (!m_userZoomedX) {
        if ((isTodayIntradayMode() || isMultiDayIntradayMode()) && m_intradaySpanHours > 0) {
          const qint64 curMinMs = m_axisX->min().toMSecsSinceEpoch();
          const qint64 curMaxMs = m_axisX->max().toMSecsSinceEpoch();
          const qint64 curSpanMs = qMax(600000LL, curMaxMs - curMinMs);
          const qint64 curCenterMs = curMinMs + curSpanMs / 2;
          if (qAbs(x - curCenterMs) >= 30000LL || xt > m_axisX->max().addSecs(-60)) {
            const qint64 halfSpanMs = curSpanMs / 2;
            m_axisX->setRange(QDateTime::fromMSecsSinceEpoch(x - halfSpanMs),
                              QDateTime::fromMSecsSinceEpoch(x + halfSpanMs));
            autoFitYForVisibleRange();
          }
        } else if (xt > m_axisX->max().addSecs(-60)) {
          const qint64 curSpanSec = qMax(600LL, m_axisX->min().secsTo(m_axisX->max()));
          const qint64 padSec = qBound(180LL, static_cast<qint64>(curSpanSec * 0.08), 900LL);
          const QDateTime newMax = xt.addSecs(padSec);
          if (m_intradaySpanHours > 0) {
            m_axisX->setRange(newMax.addSecs(-curSpanSec), newMax);
          } else {
            m_axisX->setMax(newMax);
          }
        }
      }
      if (y > m_axisY->max() || y < m_axisY->min()) {
        autoFitYForVisibleRange();
      }
    }
  }

  double high = 0.0, low = 0.0;
  HistoryCache::instance().todayHigh(high);
  HistoryCache::instance().todayLow(low);
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  if (price > 0.0) {
    double ah = 0.0, al = 0.0;
    HistoryCache::instance().todayHigh(ah);
    HistoryCache::instance().todayLow(al);
    if (ah > 0.0 && al > 0.0) {
      ForecastTracker::instance().evaluateDayRange(ah, al);
      if (!qFuzzyCompare(ah, m_lastSettledHigh) || !qFuzzyCompare(al, m_lastSettledLow)) {
        ExtremeDatabase::instance().settleForecasts(currentTypeCode(), ah, al);
        m_lastSettledHigh = ah;
        m_lastSettledLow = al;
        m_lastTrackerReloadMs = 0;
      }
      if (m_lastTrackerReloadMs == 0 || (nowMs - m_lastTrackerReloadMs) >= 30000LL) {
        ForecastTracker::instance().loadFromDatabase(currentTypeCode());
        m_lastTrackerReloadMs = nowMs;
      }
    } else {
      ForecastTracker::instance().evaluateWithActual(price, m_plotPoints);
    }
  }

  updateSidePanelValues(
      price > 0 ? price
                : (m_plotPoints.isEmpty() ? 0.0 : m_plotPoints.last().second),
      m_lastPredictPrice, m_hasPredict, high, low, m_forecastModeTag);

  {
    // 基础防抖间隔至少 60 秒，避免随着每个微小价格跳动重算临界线导致频繁变化
    qint64 intervalMs =
        qMax(60000LL, static_cast<qint64>(AppSettings::instance().forecastIntervalSec()) * 1000LL);
    // 宏观高影响日：拉长请求间隔，降低噪声
    if (EventCalendar::isHighImpactDay())
        intervalMs = qMax(intervalMs * 2, 180000LL);
    if (m_lastForecastMs == 0 || (nowMs - m_lastForecastMs) >= intervalMs) {
        updateForecast();
    }
  }
  // 交易计划触达（节流：用 tip 文本变化即可，托盘由主窗处理可选）
  if (AppSettings::instance().planEnabled() && price > 0.0) {
    const auto& ps = AppSettings::instance();
    if (ps.planInvalidPrice() > 0.0 && price <= ps.planInvalidPrice()) {
      if (m_sideTrendLabel)
        m_sideTrendLabel->setToolTip(
            m_sideTrendLabel->toolTip() + tr(" | 已触及计划失效价"));
    }
  }

  updateClockAndAdvice();
}


void ChartWindow::setCurrentMarker(qint64 xMs, double y, bool startPulse)
{
  if (!m_currentSeries)
    return;
  m_currentSeries->clear();
  m_currentSeries->append(xMs, y);
  m_currentSeries->setVisible(true);
  if (startPulse && m_pulseTimer && !m_pulseTimer->isActive())
    m_pulseTimer->start();
}

void ChartWindow::onSmoothTick()
{
  if (!isVisible() || !isIntradayMode() || !m_hasMarker)
    return;

  // 指数逼近目标价，变化大时更快、接近时更细腻
  const double diff = m_targetY - m_smoothY;
  if (qAbs(diff) < 1e-4) {
    m_smoothY = m_targetY;
  } else {
    // 每帧约 18%~28% 靠拢，约 0.3~0.6s 完成大部分过渡
    const double alpha = qBound(0.12, 0.12 + qAbs(diff) / qMax(1.0, qAbs(m_targetY)) * 40.0, 0.35);
    m_smoothY += diff * alpha;
  }

  if (m_series && m_seriesLastIndex >= 0 && m_seriesLastIndex < m_series->count()) {
    const QPointF p = m_series->at(m_seriesLastIndex);
    m_series->replace(m_seriesLastIndex, QPointF(p.x(), m_smoothY));
  }
  setCurrentMarker(m_markerXMs, m_smoothY, false);
}

void ChartWindow::onPulseTick()
{
  if (!m_currentSeries || !m_hasMarker || !isVisible() || !isIntradayMode())
    return;
  m_pulseOn = !m_pulseOn;
  // 等待下一价时末点呼吸闪烁：由 9px ~ 13px 交替，边缘高亮白光
  m_currentSeries->setMarkerSize(m_pulseOn ? 13.0 : 9.0);
  if (m_pulseOn) {
    m_currentSeries->setColor(QColor(255, 77, 79));
    m_currentSeries->setBorderColor(QColor(255, 255, 255));
  } else {
    m_currentSeries->setColor(QColor(255, 120, 120));
    m_currentSeries->setBorderColor(QColor(255, 220, 220));
  }
}

void ChartWindow::showEvent(QShowEvent *event) {
  reloadForecastHistory();
  if (!m_hasPredict && ForecastService::instance().hasValidForecast()) {
    onForecastServiceUpdated(ForecastService::instance().lastForecast());
  }
  ForecastTracker::instance().loadFromDatabase(currentTypeCode());
  m_lastTrackerReloadMs = QDateTime::currentMSecsSinceEpoch();
  updateFeeDisplay(m_plotPoints.isEmpty() ? 0.0 : m_plotPoints.last().second);

  QWidget::showEvent(event);
  if (m_clockTimer && !m_clockTimer->isActive()) {
    m_clockTimer->start();
  }
  updateClockAndAdvice();
  fetchChartFromApi();
}

void ChartWindow::hideEvent(QHideEvent *event) {
  if (m_clockTimer) m_clockTimer->stop();
  if (m_smoothTimer) m_smoothTimer->stop();
  if (m_pulseTimer) m_pulseTimer->stop();
  QWidget::hideEvent(event);
}

bool ChartWindow::eventFilter(QObject *watched, QEvent *event) {
  if (watched == m_chartView || watched == m_chartView->viewport()) {
    switch (event->type()) {
      case QEvent::Wheel: {
        auto *we = static_cast<QWheelEvent *>(event);
        QPoint pos = we->position().toPoint();
        if (watched == m_chartView->viewport())
          pos = m_chartView->viewport()->mapTo(m_chartView, pos);

        const QPointF scenePt = m_chartView->mapToScene(pos);
        const QPointF itemPt = m_chart->mapFromScene(scenePt);
        qreal centerMs = -1;
        if (m_chart->plotArea().contains(itemPt) && m_series) {
          const QPointF val = m_chart->mapToValue(itemPt, m_series);
          centerMs = val.x();
        }

        const int delta = we->angleDelta().y();
        if (delta != 0) {
          const double factor = (delta > 0) ? 0.8 : 1.25;
          zoomX(factor, centerMs);
          hideCrosshair();
        }
        return true;
      }
      case QEvent::MouseButtonPress: {
        auto *me = static_cast<QMouseEvent *>(event);
        QPoint pos = me->pos();
        if (watched == m_chartView->viewport())
          pos = m_chartView->viewport()->mapTo(m_chartView, pos);

        if (me->button() == Qt::LeftButton || me->button() == Qt::RightButton || me->button() == Qt::MiddleButton) {
          m_leftButtonPressed = true;
          m_leftPressPos = pos;
          m_panStartPos = pos;
          if (m_axisX) {
            m_panStartMinMs = m_axisX->min().toMSecsSinceEpoch();
            m_panStartMaxMs = m_axisX->max().toMSecsSinceEpoch();
          }
          return true;
        }
        break;
      }
      case QEvent::MouseMove: {
        auto *me = static_cast<QMouseEvent *>(event);
        QPoint pos = me->pos();
        if (watched == m_chartView->viewport())
          pos = m_chartView->viewport()->mapTo(m_chartView, pos);

        if (m_leftButtonPressed && !m_isPanning) {
          if ((pos - m_leftPressPos).manhattanLength() >= 3) {
            m_isPanning = true;
            m_chartView->setCursor(Qt::ClosedHandCursor);
            hideCrosshair();
          }
        }

        if (m_isPanning && m_axisX && m_chart) {
          const int dx = pos.x() - m_panStartPos.x();
          const qreal plotW = m_chart->plotArea().width();
          if (plotW > 10.0) {
            const qint64 spanMs = m_panStartMaxMs - m_panStartMinMs;
            const qint64 dtMs = static_cast<qint64>(dx * (static_cast<double>(spanMs) / plotW));
            const qint64 newMin = m_panStartMinMs - dtMs;
            const qint64 newMax = m_panStartMaxMs - dtMs;
            m_axisX->setRange(QDateTime::fromMSecsSinceEpoch(newMin),
                              QDateTime::fromMSecsSinceEpoch(newMax));
            updateDaySeparators();
          }
          return true;
        }
        updateCrosshair(pos);
        break;
      }
      case QEvent::MouseButtonRelease: {
        auto *me = static_cast<QMouseEvent *>(event);
        QPoint pos = me->pos();
        if (watched == m_chartView->viewport())
          pos = m_chartView->viewport()->mapTo(m_chartView, pos);

        m_leftButtonPressed = false;
        if (m_isPanning) {
          m_isPanning = false;
          m_userZoomedX = true;
          m_chartView->unsetCursor();
          autoFitYForVisibleRange();
          updateCrosshair(pos);
          return true;
        }
        break;
      }
      case QEvent::MouseButtonDblClick: {
        resetZoomRange();
        return true;
      }
      case QEvent::Leave: {
        if (!m_isPanning)
          hideCrosshair();
        break;
      }
      default:
        break;
    }
  }
  return QWidget::eventFilter(watched, event);
}

void ChartWindow::zoomX(double factor, qreal centerMs)
{
    if (!m_axisX || factor <= 0.0)
        return;
    const qint64 curMin = m_axisX->min().toMSecsSinceEpoch();
    const qint64 curMax = m_axisX->max().toMSecsSinceEpoch();
    const qint64 curSpan = curMax - curMin;
    if (curSpan <= 0)
        return;

    // 限制最小跨度 3 分钟 (180,000 ms)，最大跨度 60 天
    const qint64 newSpan = qBound(180000LL, static_cast<qint64>(curSpan * factor), 86400000LL * 60LL);
    if (newSpan == curSpan)
        return;

    qint64 center = (centerMs > 0) ? static_cast<qint64>(centerMs) : (curMin + curSpan / 2);
    if (center < curMin || center > curMax)
        center = curMin + curSpan / 2;

    const double ratio = static_cast<double>(center - curMin) / static_cast<double>(curSpan);
    const qint64 newMin = center - static_cast<qint64>(newSpan * ratio);
    const qint64 newMax = newMin + newSpan;

    m_userZoomedX = true;
    m_axisX->setRange(QDateTime::fromMSecsSinceEpoch(newMin),
                      QDateTime::fromMSecsSinceEpoch(newMax));
    autoFitYForVisibleRange();
}

void ChartWindow::panX(qreal deltaPx)
{
    if (!m_axisX || !m_chart || qFuzzyIsNull(deltaPx))
        return;
    const qreal plotW = m_chart->plotArea().width();
    if (plotW <= 10.0)
        return;
    const qint64 curMin = m_axisX->min().toMSecsSinceEpoch();
    const qint64 curMax = m_axisX->max().toMSecsSinceEpoch();
    const qint64 spanMs = curMax - curMin;
    const qint64 dtMs = static_cast<qint64>(deltaPx * (static_cast<double>(spanMs) / plotW));
    m_userZoomedX = true;
    m_axisX->setRange(QDateTime::fromMSecsSinceEpoch(curMin - dtMs),
                      QDateTime::fromMSecsSinceEpoch(curMax - dtMs));
    autoFitYForVisibleRange();
}

void ChartWindow::applyFitDataRange()
{
    if (!m_axisX || m_plotPoints.isEmpty())
        return;

    const QDateTime tFirst = m_plotPoints.first().first;
    const QDateTime tLast = m_plotPoints.last().first;
    const qint64 spanSec = tFirst.secsTo(tLast);

    // 前后留 3% 边距，至少留 60 秒
    const qint64 padSec = qMax(60LL, static_cast<qint64>(qMax(spanSec, 1800LL) * 0.03));
    m_axisX->setRange(tFirst.addSecs(-padSec), tLast.addSecs(padSec));
    m_isCompactView = true;
    autoFitYForVisibleRange();
}

void ChartWindow::applyIntradaySpanRange()
{
    if (!m_axisX)
        return;

    QDateTime overlayFirst;
    QDateTime overlayLast;
    if (!m_plotPoints.isEmpty()) {
        overlayFirst = m_plotPoints.first().first;
        overlayLast = m_plotPoints.last().first;
    }
    if (!m_activeOverlayCurves.isEmpty()) {
        for (const auto& curve : m_activeOverlayCurves) {
            if (!curve.series || !curve.series->isVisible() || curve.mappedPoints.isEmpty())
                continue;
            if (!overlayFirst.isValid() || curve.mappedPoints.first().first < overlayFirst)
                overlayFirst = curve.mappedPoints.first().first;
            if (!overlayLast.isValid() || curve.mappedPoints.last().first > overlayLast)
                overlayLast = curve.mappedPoints.last().first;
        }
    }
    if (!overlayFirst.isValid() || !overlayLast.isValid())
        return;

    const QDateTime todayFirst = m_plotPoints.isEmpty() ? overlayFirst : m_plotPoints.first().first;
    const QDateTime todayLast = m_plotPoints.isEmpty() ? QDateTime::currentDateTime() : m_plotPoints.last().first;

    QDateTime minTime;
    QDateTime maxTime;

    if (m_intradaySpanHours > 0) {
        const qint64 spanSec = static_cast<qint64>(m_intradaySpanHours) * 3600LL;
        if (isTodayIntradayMode() || isMultiDayIntradayMode()) {
            // 默认打开/重定位时，让今日当前点位于水平显示中心（左侧看今日与昨日同刻走势，右侧看昨日后续走势对照）
            const qint64 halfSpanSec = spanSec / 2;
            const QDateTime centerTime = todayLast;
            minTime = centerTime.addSecs(-halfSpanSec);
            maxTime = centerTime.addSecs(halfSpanSec);
        } else {
            const QDateTime now = QDateTime::currentDateTime();
            const QDateTime latestTime = (now > todayLast && now.date() == todayLast.date()) ? now : todayLast;
            minTime = latestTime.addSecs(-spanSec);
            if (minTime < todayFirst) {
                minTime = todayFirst.addSecs(-180);
            }
            const qint64 rightPadSec = qBound(240LL, static_cast<qint64>(spanSec * 0.08), 1500LL);
            maxTime = latestTime.addSecs(rightPadSec);
        }
    } else {
        const QDateTime now = QDateTime::currentDateTime();
        const QDateTime latestTime = (now > overlayLast && now.date() == overlayLast.date()) ? now : overlayLast;
        const qint64 actualSpanSec = qMax(1800LL, overlayFirst.secsTo(latestTime));
        const qint64 leftPadSec = qBound(120LL, static_cast<qint64>(actualSpanSec * 0.02), 600LL);
        const qint64 rightPadSec = qBound(300LL, static_cast<qint64>(actualSpanSec * 0.06), 1800LL);
        minTime = overlayFirst.addSecs(-leftPadSec);
        maxTime = latestTime.addSecs(rightPadSec);
    }

    m_axisX->setRange(minTime, maxTime);
    m_defaultMinX = minTime;
    m_defaultMaxX = maxTime;
    autoFitYForVisibleRange();
}

void ChartWindow::resetZoomRange()
{
    if (!m_axisX)
        return;

    m_userZoomedX = false;
    m_isCompactView = false;
    if (isMultiDayIntradayMode() && m_defaultMinX.isValid() && m_defaultMaxX.isValid()) {
        m_axisX->setRange(m_defaultMinX, m_defaultMaxX);
        autoFitYForVisibleRange();
        return;
    }
    if (isIntradayMode() && !m_plotPoints.isEmpty()) {
        applyIntradaySpanRange();
        return;
    }
    if (m_defaultMinX.isValid() && m_defaultMaxX.isValid()) {
        m_axisX->setRange(m_defaultMinX, m_defaultMaxX);
    } else if (isIntradayMode()) {
        const QDateTime dayStart = QDateTime(QDate::currentDate(), QTime(0, 0, 0));
        m_axisX->setRange(dayStart, dayStart.addDays(1));
    }
    autoFitYForVisibleRange();
}

void ChartWindow::autoFitYForVisibleRange()
{
    if (!m_axisX || !m_axisY || m_plotPoints.isEmpty())
        return;

    const qint64 minX = m_axisX->min().toMSecsSinceEpoch();
    const qint64 maxX = m_axisX->max().toMSecsSinceEpoch();

    double vMin = 1e9, vMax = -1e9;
    int count = 0;

    if (!m_activeOverlayCurves.isEmpty()) {
        for (const auto& curve : m_activeOverlayCurves) {
            if (!curve.series || !curve.series->isVisible())
                continue;
            for (const auto& pt : curve.mappedPoints) {
                const qint64 t = pt.first.toMSecsSinceEpoch();
                if (t >= minX && t <= maxX && pt.second > 0.0) {
                    vMin = qMin(vMin, pt.second);
                    vMax = qMax(vMax, pt.second);
                    count++;
                }
            }
        }
    }
    if (count == 0) {
        for (const auto& pt : m_plotPoints) {
            const qint64 t = pt.first.toMSecsSinceEpoch();
            if (t >= minX && t <= maxX && pt.second > 0.0) {
                vMin = qMin(vMin, pt.second);
                vMax = qMax(vMax, pt.second);
                count++;
            }
        }
    }

    if (count > 0 && vMax >= vMin) {
        const double actualSpan = vMax - vMin;
        if (m_hasPredict && isTodayIntradayMode()) {
            const double allowPad = qMax(actualSpan * 1.5, ((vMin + vMax) * 0.5) * 0.008);
            if (m_lastPredictLow > 0 && m_lastPredictLow < vMin && (vMin - m_lastPredictLow) <= allowPad)
                vMin = m_lastPredictLow;
            if (m_lastPredictHigh > 0 && m_lastPredictHigh > vMax && (m_lastPredictHigh - vMax) <= allowPad)
                vMax = m_lastPredictHigh;
        }

        const double midPrice = (vMin + vMax) * 0.5;
        // 最小视觉量程保底：至少为中位价的 0.45%（防止窄幅波动被纵向拉满全屏显得极度陡峭）
        const double minVisualSpan = qMax(1.2, midPrice * 0.0045);
        if ((vMax - vMin) < minVisualSpan) {
            const double half = minVisualSpan * 0.5;
            vMin = midPrice - half;
            vMax = midPrice + half;
        }

        const double span = qMax(1.0, vMax - vMin);
        const double margin = qMax(0.4, span * 0.16);
        m_axisY->setRange(vMin - margin, vMax + margin);
    }
    updateDaySeparators();
}

int ChartWindow::nearestPointIndex(qreal xMsecs) const {
  if (m_plotPoints.isEmpty())
    return -1;
  const qint64 target = static_cast<qint64>(xMsecs);
  auto it = std::lower_bound(m_plotPoints.begin(), m_plotPoints.end(), target,
      [](const QPair<QDateTime, double>& pt, qint64 t) {
          return pt.first.toMSecsSinceEpoch() < t;
      });
  if (it == m_plotPoints.end())
      return static_cast<int>(m_plotPoints.size() - 1);
  if (it == m_plotPoints.begin())
      return 0;
  const int idx = static_cast<int>(std::distance(m_plotPoints.begin(), it));
  const qint64 d1 = qAbs(m_plotPoints[idx - 1].first.toMSecsSinceEpoch() - target);
  const qint64 d2 = qAbs(m_plotPoints[idx].first.toMSecsSinceEpoch() - target);
  return (d1 <= d2) ? (idx - 1) : idx;
}

void ChartWindow::updateCrosshair(const QPoint &viewPos) {
  if (!m_chart || (m_plotPoints.isEmpty() && m_activeOverlayCurves.isEmpty()))
    return;

  const QPointF scenePt = m_chartView->mapToScene(viewPos);
  const QPointF itemPt = m_chart->mapFromScene(scenePt);
  const QRectF plotRect = m_chart->plotArea();
  if (!plotRect.contains(itemPt)) {
    hideCrosshair();
    return;
  }

  const QPointF value = m_chart->mapToValue(itemPt, m_series);
  const qint64 mouseMs = static_cast<qint64>(value.x());
  const bool inIntraday = isIntradayMode();

  // 辅助 lambda：在已映射的分时点集中二分查找距离 targetMs 最近的点索引
  auto findNearestInMapped = [](const QVector<QPair<QDateTime, double>>& pts, qint64 targetMs, qint64 maxDistMs) -> int {
      if (pts.isEmpty()) return -1;
      auto it = std::lower_bound(pts.begin(), pts.end(), targetMs,
          [](const QPair<QDateTime, double>& pt, qint64 ms) {
              return pt.first.toMSecsSinceEpoch() < ms;
          });
      int idx = 0;
      if (it == pts.end()) {
          idx = static_cast<int>(pts.size() - 1);
      } else if (it == pts.begin()) {
          idx = 0;
      } else {
          int prevIdx = static_cast<int>(std::distance(pts.begin(), it)) - 1;
          int currIdx = prevIdx + 1;
          qint64 d1 = qAbs(pts[prevIdx].first.toMSecsSinceEpoch() - targetMs);
          qint64 d2 = qAbs(pts[currIdx].first.toMSecsSinceEpoch() - targetMs);
          idx = (d1 <= d2) ? prevIdx : currIdx;
      }
      if (maxDistMs > 0 && qAbs(pts[idx].first.toMSecsSinceEpoch() - targetMs) > maxDistMs) {
          return -1;
      }
      return idx;
  };

  QDateTime t;
  double snappedPrice = 0.0;
  QColor focusedColor;
  bool isFutureTime = false;
  double todayCurrentPrice = 0.0;
  if (!m_plotPoints.isEmpty()) {
      todayCurrentPrice = m_plotPoints.last().second;
  }

  const qint64 todayLastMs = m_plotPoints.isEmpty() ? 0 : m_plotPoints.last().first.toMSecsSinceEpoch();
  // 分时模式下，若鼠标时间明显超出今日已发生的最晚分时点（超出 45 秒），判定为查看今日后续/未来时段
  if (inIntraday && todayLastMs > 0 && mouseMs > todayLastMs + 45000) {
      isFutureTime = true;
  }

  int bestCurveIdx = -1;
  qreal bestDistScore = 1e9;
  QPointF bestChartPt;

  // 1. 尝试从多日叠加曲线（今日、昨日、前日等）中寻找吸附点
  if (inIntraday && !m_activeOverlayCurves.isEmpty()) {
      for (int i = 0; i < m_activeOverlayCurves.size(); ++i) {
          const auto& curve = m_activeOverlayCurves.at(i);
          if (!curve.series || !curve.series->isVisible() || curve.mappedPoints.isEmpty())
              continue;

          // 若鼠标处于今日尚未到达的未来时段，今日分时线 (i == 0) 不存在该时刻，跳过今日线
          if (isFutureTime && i == 0)
              continue;

          const int ptIdx = findNearestInMapped(curve.mappedPoints, mouseMs, 30 * 60 * 1000);
          if (ptIdx < 0)
              continue;

          const auto& pt = curve.mappedPoints.at(ptIdx);
          const QPointF ptPos = m_chart->mapToPosition(QPointF(pt.first.toMSecsSinceEpoch(), pt.second), m_series);
          const qreal distX = qAbs(ptPos.x() - itemPt.x());
          const qreal distY = qAbs(ptPos.y() - itemPt.y());
          // 综合距离：X 距离占比适度，Y 距离用于多线重叠时准确吸附鼠标最靠近的那根曲线
          const qreal score = distX * 0.4 + distY;
          if (score < bestDistScore) {
              bestDistScore = score;
              bestCurveIdx = i;
              t = pt.first;
              snappedPrice = pt.second;
              focusedColor = curve.color;
              bestChartPt = ptPos;
          }
      }
  }

  // 2. 兜底回退：若未从叠加曲线吸附成功（如非分时单日或日线模式）
  if (bestCurveIdx < 0) {
      if (m_plotPoints.isEmpty()) {
          hideCrosshair();
          return;
      }
      const int idx = nearestPointIndex(mouseMs);
      if (idx < 0) {
          hideCrosshair();
          return;
      }
      t = m_plotPoints.at(idx).first;
      snappedPrice = m_plotPoints.at(idx).second;
      bestChartPt = m_chart->mapToPosition(QPointF(t.toMSecsSinceEpoch(), snappedPrice), m_series);
      const bool dark = AppSettings::instance().darkTheme();
      focusedColor = dark ? QColor(110, 168, 254) : QColor(0, 82, 217);
  }

  // 3. 更新十字准星（垂直横轴竖线 + 垂直竖轴横线 + 曲线吸附圆点）
  if (m_crosshairVLine && m_crosshairHLine) {
    const qreal crossX = qBound(plotRect.left(), bestChartPt.x(), plotRect.right());
    qreal crossY = itemPt.y();
    if (qAbs(itemPt.y() - bestChartPt.y()) <= 45.0) {
      crossY = bestChartPt.y();
    }
    crossY = qBound(plotRect.top(), crossY, plotRect.bottom());

    m_crosshairVLine->setLine(crossX, plotRect.top(), crossX, plotRect.bottom());
    m_crosshairHLine->setLine(plotRect.left(), crossY, plotRect.right(), crossY);
    m_crosshairVLine->show();
    m_crosshairHLine->show();

    if (m_crosshairDot) {
      const qreal dotY = qBound(plotRect.top(), bestChartPt.y(), plotRect.bottom());
      m_crosshairDot->setPos(crossX, dotY);
      if (focusedColor.isValid()) {
        m_crosshairDot->setBrush(QBrush(focusedColor));
      }
      m_crosshairDot->show();
    }
  }

  // 区分主源是积存金还是伦敦金
  const QString code = currentTypeCode();
  const bool primaryIsLondon = (code == QStringLiteral("gj") || code == QStringLiteral("xau"));
  const QString secCode = primaryIsLondon ? QStringLiteral("zs") : QStringLiteral("gj");

  // 若尚未加载对应副源分时点且本地数据库存在样本，则按需就地补载
  if (m_secondaryPlotPoints.isEmpty()) {
    const auto dbSamples = ExtremeDatabase::instance().loadIntradaySamples(t.date(), secCode);
    if (!dbSamples.isEmpty()) {
      m_secondaryPlotPoints = dbSamples;
      std::sort(m_secondaryPlotPoints.begin(), m_secondaryPlotPoints.end(),
                [](const auto &a, const auto &b) { return a.first < b.first; });
      m_lastCounterpartPrice = m_secondaryPlotPoints.last().second;
    }
  }

  // 检索匹配时刻 t 的副源报价（二分查找最贴近时间点）
  double counterpartPrice = 0.0;
  if (!isFutureTime && !m_secondaryPlotPoints.isEmpty()) {
    const qint64 targetMs = t.toMSecsSinceEpoch();
    auto it = std::lower_bound(m_secondaryPlotPoints.begin(), m_secondaryPlotPoints.end(), targetMs,
        [](const QPair<QDateTime, double>& pt, qint64 ms) {
            return pt.first.toMSecsSinceEpoch() < ms;
        });
    int secIdx = 0;
    if (it == m_secondaryPlotPoints.end()) {
      secIdx = static_cast<int>(m_secondaryPlotPoints.size() - 1);
    } else if (it == m_secondaryPlotPoints.begin()) {
      secIdx = 0;
    } else {
      int prevIdx = static_cast<int>(std::distance(m_secondaryPlotPoints.begin(), it)) - 1;
      int currIdx = prevIdx + 1;
      qint64 d1 = qAbs(m_secondaryPlotPoints[prevIdx].first.toMSecsSinceEpoch() - targetMs);
      qint64 d2 = qAbs(m_secondaryPlotPoints[currIdx].first.toMSecsSinceEpoch() - targetMs);
      secIdx = (d1 <= d2) ? prevIdx : currIdx;
    }
    const qint64 diffSec = qAbs(m_secondaryPlotPoints.at(secIdx).first.secsTo(t));
    if (diffSec <= 1800) {
      counterpartPrice = m_secondaryPlotPoints.at(secIdx).second;
    }
  }
  if (!isFutureTime && counterpartPrice <= 0.0) {
    counterpartPrice = m_lastCounterpartPrice;
  }

  double jicunjinPrice = 0.0;
  double londonGoldPrice = 0.0;
  QString jicunjinName;

  if (primaryIsLondon) {
    londonGoldPrice = isFutureTime ? 0.0 : snappedPrice;
    jicunjinPrice = counterpartPrice;
    jicunjinName = tr("浙商积存金");
  } else {
    jicunjinPrice = isFutureTime ? 0.0 : snappedPrice;
    londonGoldPrice = counterpartPrice;
    const QString canName = PriceService::canonicalSourceName(code);
    jicunjinName = canName.contains(QStringLiteral("积存金")) ? canName : (canName + tr("·积存金"));
  }

  QString timeStr;
  if (!inIntraday) {
    timeStr = t.toString(QStringLiteral("yyyy-MM-dd"));
  } else if (m_periodCombo && m_periodCombo->currentData().toInt() == 1) {
    timeStr = t.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
  } else {
    timeStr = t.toString(QStringLiteral("HH:mm:ss"));
  }

  QStringList lines;
  if (inIntraday) {
    if (isFutureTime) {
      lines << QStringLiteral("<span style='color:#a0aec0;'>🕒 %1 (形态对比·未来时段)</span>").arg(timeStr);
    } else {
      lines << QStringLiteral("<span style='color:#a0aec0;'>🕒 %1 (同时刻对比)</span>").arg(timeStr);
    }

    double day0Price = 0.0;
    if (!m_activeOverlayCurves.isEmpty()) {
      const qint64 targetMs = t.toMSecsSinceEpoch();
      for (int i = 0; i < m_activeOverlayCurves.size(); ++i) {
        const auto& curve = m_activeOverlayCurves.at(i);
        if (!curve.series || !curve.series->isVisible() || curve.mappedPoints.isEmpty())
          continue;

        const int ptIdx = findNearestInMapped(curve.mappedPoints, targetMs, 30 * 60 * 1000);
        const double ptPrice = (ptIdx >= 0) ? curve.mappedPoints[ptIdx].second : 0.0;
        const QString colorHex = curve.color.name();
        const bool isFocused = (i == bestCurveIdx);

        if (i == 0) {
          if (isFutureTime || ptIdx < 0) {
            lines << QStringLiteral("<span style='color:%1;'>● %2: 尚未发生 (现价: %3 元/g)</span>")
                         .arg(colorHex, curve.name)
                         .arg(todayCurrentPrice > 0.0 ? QString::number(todayCurrentPrice, 'f', 2) : tr("--.--"));
          } else {
            day0Price = ptPrice;
            const QString focusStyle = isFocused ? QStringLiteral("font-weight:bold;text-decoration:underline;") : QStringLiteral("font-weight:bold;");
            lines << QStringLiteral("<span style='color:%1;%2'>● %3: %4 元/g</span>")
                         .arg(colorHex)
                         .arg(focusStyle)
                         .arg(curve.name)
                         .arg(ptPrice, 0, 'f', 2);
          }
        } else {
          if (ptIdx >= 0 && ptPrice > 0.0) {
            QString diffText;
            if (day0Price > 0.0) {
              const double diff = day0Price - ptPrice;
              diffText = QStringLiteral(" (%1%2)")
                             .arg(diff >= 0.0 ? QStringLiteral("+") : QStringLiteral(""))
                             .arg(diff, 0, 'f', 2);
            } else if (todayCurrentPrice > 0.0) {
              const double diff = todayCurrentPrice - ptPrice;
              diffText = QStringLiteral(" (较今日现价 %1%2)")
                             .arg(diff >= 0.0 ? QStringLiteral("+") : QStringLiteral(""))
                             .arg(diff, 0, 'f', 2);
            }
            const QString focusStyle = isFocused ? QStringLiteral("font-weight:bold;text-decoration:underline;") : QStringLiteral("font-weight:600;");
            lines << QStringLiteral("<span style='color:%1;%2'>● %3: %4 元/g%5</span>")
                         .arg(colorHex)
                         .arg(focusStyle)
                         .arg(curve.name)
                         .arg(ptPrice, 0, 'f', 2)
                         .arg(diffText);
          } else {
            lines << QStringLiteral("<span style='color:%1;'>● %2: --.--</span>")
                         .arg(colorHex, curve.name);
          }
        }
      }
    } else {
      if (jicunjinPrice > 0.0) {
        lines << QStringLiteral("<span style='color:#ffd591;font-weight:bold;'>💰 %1: %2 元/g</span>")
                     .arg(jicunjinName)
                     .arg(jicunjinPrice, 0, 'f', 2);
      } else {
        lines << QStringLiteral("<span style='color:#ffd591;font-weight:bold;'>💰 %1: --.-- 元/g</span>")
                     .arg(jicunjinName);
      }
    }

    if (londonGoldPrice > 0.0 && !isFutureTime) {
      lines << QStringLiteral("<span style='color:#70bfff;font-weight:bold;'>🌍 伦敦金(XAU): $%1/oz</span>")
                   .arg(londonGoldPrice, 0, 'f', 2);
    }
  } else {
    lines << QStringLiteral("<span style='color:#a0aec0;'>🕒 %1</span>").arg(timeStr);
    if (jicunjinPrice > 0.0) {
      lines << QStringLiteral("<span style='color:#ffd591;font-weight:bold;'>💰 %1: %2 元/g</span>")
                   .arg(jicunjinName)
                   .arg(jicunjinPrice, 0, 'f', 2);
    }
    if (londonGoldPrice > 0.0) {
      lines << QStringLiteral("<span style='color:#70bfff;font-weight:bold;'>🌍 伦敦金(XAU): $%1/oz</span>")
                   .arg(londonGoldPrice, 0, 'f', 2);
    }
  }

  // 若处于预测极值状态，提示标注
  if (m_hasPredict && inIntraday) {
    if (!isFutureTime) {
      if (m_lastPredictLow > 0.0 && snappedPrice < m_lastPredictLow && bestCurveIdx == 0) {
        lines << QStringLiteral("<span style='color:#5cdbd3;font-size:11px;'>⚠️ 今日已破推演低点</span>");
      } else if (m_lastPredictHigh > 0.0 && snappedPrice > m_lastPredictHigh && bestCurveIdx == 0) {
        lines << QStringLiteral("<span style='color:#ff7875;font-size:11px;'>🚀 今日已破推演高点</span>");
      }
    } else {
      if (m_lastPredictLow > 0.0 && m_lastPredictHigh > 0.0) {
        lines << QStringLiteral("<span style='color:#a0aec0;font-size:11px;'>🎯 今日推演区间: %1 ~ %2</span>")
                     .arg(m_lastPredictLow, 0, 'f', 2).arg(m_lastPredictHigh, 0, 'f', 2);
      }
    }
  }

  m_tipLabel->setText(lines.join(QStringLiteral("<br/>")));
  m_tipLabel->adjustSize();

  int tx = viewPos.x() + 14;
  int ty = viewPos.y() + 14;
  if (tx + m_tipLabel->width() > m_chartView->width() - 4)
    tx = viewPos.x() - m_tipLabel->width() - 10;
  if (ty + m_tipLabel->height() > m_chartView->height() - 4)
    ty = viewPos.y() - m_tipLabel->height() - 10;
  m_tipLabel->move(qMax(2, tx), qMax(2, ty));
  m_tipLabel->show();
  m_tipLabel->raise();
}

void ChartWindow::hideCrosshair() {
  if (m_tipLabel)
    m_tipLabel->hide();
  if (m_crosshairVLine)
    m_crosshairVLine->hide();
  if (m_crosshairHLine)
    m_crosshairHLine->hide();
  if (m_crosshairDot)
    m_crosshairDot->hide();
}

/**
 * 短时推演模型（非外部大模型）：
 * 1) 取最近约 15～30 个分时点
 * 2) 对 (时间, 价格) 做加权线性回归，得到斜率（元/秒）
 * 3) 叠加短窗动量衰减，生成未来 120 秒、步长 10 秒的路径
 * 仅供参考，不构成投资建议
 */
/**
 * 预测「当日最高 / 最低」：
 * - 不低于已出现的今高、不高于已出现的今低之外的合理扩张
 * - 扩张幅度由近窗波动、已走振幅、剩余时间共同决定
 * - 硬顶：全日预期振幅不超过现价约 1.2%（积存金尺度）
 */
bool ChartWindow::computeDayRangeForecast(double& outPredHigh, double& outPredLow) const
{
    outPredHigh = 0.0;
    outPredLow = 0.0;
    if (m_plotPoints.size() < 3)
        return false;

    std::vector<goldsdk::IntradayPoint> pts;
    pts.reserve(static_cast<size_t>(m_plotPoints.size()));
    for (const auto& p : m_plotPoints) {
        goldsdk::IntradayPoint ip;
        ip.epochMs = p.first.toMSecsSinceEpoch();
        ip.price = p.second;
        pts.push_back(ip);
    }
    double actHigh = 0.0, actLow = 0.0;
    HistoryCache::instance().todayHigh(actHigh);
    HistoryCache::instance().todayLow(actLow);
    const QString code = currentTypeCode();
    const bool isDomestic = goldsdk::isDomesticGoldSource(code.toStdString());
    const QTime nowT = QTime::currentTime();
    // 交易时段进度：国内积存金含 00:00–02:30 夜市延续与 09:00–23:30 主时段；伦敦金 0–24
    double dayFrac = 0.0;
    if (!isDomestic) {
        dayFrac = nowT.msecsSinceStartOfDay() / (24.0 * 3600.0 * 1000.0);
    } else {
        const int nowM = nowT.hour() * 60 + nowT.minute();
        if (nowM <= 2 * 60 + 30) {
            dayFrac = 0.90 + 0.09 * (static_cast<double>(nowM) / 150.0);
        } else {
            const int startM = 9 * 60;
            const int endM = 23 * 60 + 30;
            if (nowM <= startM)
                dayFrac = 0.02;
            else if (nowM >= endM)
                dayFrac = 0.94;
            else
                dayFrac = 0.02 + 0.90 * static_cast<double>(nowM - startM) / static_cast<double>(endM - startM);
        }
    }
    auto& db = ExtremeDatabase::instance();
    goldsdk::ForecastContext fctx;
    fctx.source = code.toStdString();
    fctx.isDomesticGold = isDomestic;
    fctx.actHigh = actHigh;
    fctx.actLow = actLow;
    fctx.dayFraction = dayFrac;
    fctx.atr = db.computeAtr(10, code);
    fctx.prevClose = db.previousClose(code);
    fctx.dailyBars = db.loadRecentDailyBars(45, code);
    if (fctx.dailyBars.size() >= 10) {
        fctx.multiDayTrend = goldsdk::ForecastEngine::multiDayTrendFromBars(fctx.dailyBars);
    }
    fctx.historicalPeakBucketCounts = db.loadHistoricalPeakBucketCounts(60, code);
    fctx.historicalBucketVarWeights = db.loadHistoricalBucketVarWeights(20, code);
    fctx.crossMarketLeadSignal = db.computeCrossMarketLeadSignal(code);
    fctx.sentimentScore = SentimentService::instance().recentMarketImpact(6).decayedScore;
    const auto conf = db.computeAsymmetricConformalScale(code, 30);
    fctx.conformalScale = conf.symmetricScale;
    fctx.conformalHighScale = conf.highScale;
    fctx.conformalLowScale = conf.lowScale;
    const auto fr = goldsdk::ForecastEngine::dayRangeWithContext(pts, fctx);
    if (!fr.valid)
        return false;
    outPredHigh = fr.predHigh;
    outPredLow = fr.predLow;
    return true;
}

void ChartWindow::updateForecast() {
  if (!isIntradayMode() || m_plotPoints.isEmpty()) {
    m_hasPredict = false;
    return;
  }
  if (!m_hasPredict && ForecastService::instance().hasValidForecast()) {
    onForecastServiceUpdated(ForecastService::instance().lastForecast());
  }
  ForecastService::instance().requestForecast(currentTypeCode());
}

void ChartWindow::applyForecastPoints(
    const QVector<QPair<QDateTime, double>> &forecast, const QString &modeTag) {
  Q_UNUSED(forecast);
  Q_UNUSED(modeTag);
}


void ChartWindow::appendForecastHistoryItem(const QDateTime& when, const QString& mode,
                                            const QString& brief, double ph, double pl,
                                            const QString& highTime, const QString& lowTime,
                                            const QString& catalyst)
{
    if (!m_sideForecastList)
        return;

    const QString timeStr = when.isValid() ? when.toString(QStringLiteral("HH:mm"))
                                           : QDateTime::currentDateTime().toString(QStringLiteral("HH:mm"));
    const QString normHTime = ForecastService::normalizeTo24HourTime(highTime);
    const QString normLTime = ForecastService::normalizeTo24HourTime(lowTime);

    const bool isBullishNews = catalyst.contains(QStringLiteral("利多")) || brief.contains(QStringLiteral("利多"));
    const bool isBearishNews = catalyst.contains(QStringLiteral("利空")) || brief.contains(QStringLiteral("利空"));

    QString badgePrefix;
    if (isBullishNews) {
        badgePrefix = QStringLiteral("🟢【利多消息驱动】\n");
    } else if (isBearishNews) {
        badgePrefix = QStringLiteral("🔴【利空消息驱动】\n");
    }

    QString text = QStringLiteral("%1🕒 %2 [%3] 预高: %4 | 预低: %5\n极值时段: 高 %6 | 低 %7")
                       .arg(badgePrefix)
                       .arg(timeStr)
                       .arg(mode)
                       .arg(ph, 0, 'f', 2)
                       .arg(pl, 0, 'f', 2)
                       .arg(normHTime.isEmpty() ? QStringLiteral("—") : normHTime)
                       .arg(normLTime.isEmpty() ? QStringLiteral("—") : normLTime);

    if (!catalyst.trimmed().isEmpty()) {
        QString catShort = catalyst.trimmed();
        if (catShort.length() > 50) {
            catShort = catShort.left(47) + QStringLiteral("...");
        }
        text += QStringLiteral("\n催化: %1").arg(catShort);
    } else if (!brief.trimmed().isEmpty() && brief != mode) {
        QString briefShort = brief.trimmed();
        if (briefShort.length() > 50) {
            briefShort = briefShort.left(47) + QStringLiteral("...");
        }
        text += QStringLiteral("\n简评: %1").arg(briefShort);
    }

    QString newsEval = tr("技术面基准");
    if (isBullishNews) newsEval = tr("🟢 突发利多消息催化");
    else if (isBearishNews) newsEval = tr("🔴 突发利空消息承压");

    const QString tip = QStringLiteral(
        "【推演时间】%1\n"
        "【模型通道】%2\n"
        "【消息研判】%3\n"
        "【预期最高】%4 (高点时段: %5)\n"
        "【预期最低】%6 (低点时段: %7)\n"
        "【核心催化】%8\n"
        "【情景简述】%9")
        .arg(when.isValid() ? when.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : timeStr)
        .arg(mode)
        .arg(newsEval)
        .arg(ph, 0, 'f', 2)
        .arg(normHTime.isEmpty() ? QStringLiteral("未指定") : normHTime)
        .arg(pl, 0, 'f', 2)
        .arg(normLTime.isEmpty() ? QStringLiteral("未指定") : normLTime)
        .arg(catalyst.isEmpty() ? QStringLiteral("无") : catalyst)
        .arg(brief.isEmpty() ? QStringLiteral("无") : brief);

    auto* item = new QListWidgetItem(text);
    item->setToolTip(tip);
    if (isBullishNews) {
        item->setBackground(QBrush(QColor(13, 40, 24)));      // 深翡翠绿高亮底色
        item->setForeground(QBrush(QColor(149, 222, 100)));   // 浅翠绿加粗文字
        QFont f = item->font();
        f.setBold(true);
        item->setFont(f);
    } else if (isBearishNews) {
        item->setBackground(QBrush(QColor(45, 19, 22)));      // 暗红宝石高亮底色
        item->setForeground(QBrush(QColor(255, 120, 117)));   // 珊瑚红加粗文字
        QFont f = item->font();
        f.setBold(true);
        item->setFont(f);
    }
    m_sideForecastList->addItem(item);
    m_sideForecastList->scrollToItem(item, QAbstractItemView::PositionAtBottom);
    m_sideForecastList->setCurrentItem(item);
}

void ChartWindow::reloadForecastHistory()
{
    if (!m_sideForecastList)
        return;
    m_sideForecastList->clear();
    const auto logs = ExtremeDatabase::instance().loadForecastLogsForDay(
        QDate::currentDate(), currentTypeCode());
    for (const auto& e : logs) {
        QString brief = e.brief;
        if (brief.isEmpty())
            brief = e.mode;
        appendForecastHistoryItem(e.madeAt, e.mode, brief, e.predHigh, e.predLow,
                                  e.predHighTime, e.predLowTime, e.catalyst);
    }
    if (m_sideForecastList->count() > 0) {
        auto* last = m_sideForecastList->item(m_sideForecastList->count() - 1);
        m_sideForecastList->scrollToItem(last, QAbstractItemView::PositionAtBottom);
        m_sideForecastList->setCurrentItem(last);
        if (!logs.isEmpty()) {
            const auto& e = logs.last();
            m_lastListLogMs = e.madeAt.isValid() ? e.madeAt.toMSecsSinceEpoch() : 0;
            m_lastListPredHigh = e.predHigh;
            m_lastListPredLow = e.predLow;
            m_lastListHighTime = ForecastService::normalizeTo24HourTime(e.predHighTime);
            m_lastListLowTime = ForecastService::normalizeTo24HourTime(e.predLowTime);
        }
    }
}

void ChartWindow::updateSidePanelValues(double current, double predict,
                                        bool hasPredict, double high,
                                        double low, const QString &modeTag) {
  auto setNum = [](QLabel *lab, double v) {
    if (!lab)
      return;
    lab->setText(v > 0.0 ? QString::number(v, 'f', 2) : QStringLiteral("--.--"));
  };
  setNum(m_sideCurrentLabel, current);
  setNum(m_sideHighLabel, high);
  setNum(m_sideLowLabel, low);

  if (hasPredict && m_lastPredictHigh > 0.0 && m_lastPredictLow > 0.0) {
    if (current > 0.0 && current > m_lastPredictHigh) {
      m_sidePredictHighLabel->setText(QStringLiteral("%1 (突破)").arg(m_lastPredictHigh, 0, 'f', 2));
      m_sidePredictHighLabel->setToolTip(tr("当前实时价格已突破预期最高阻力位！"));
    } else {
      setNum(m_sidePredictHighLabel, m_lastPredictHigh);
      m_sidePredictHighLabel->setToolTip(QString());
    }

    if (current > 0.0 && current < m_lastPredictLow) {
      m_sidePredictLowLabel->setText(QStringLiteral("%1 (击穿)").arg(m_lastPredictLow, 0, 'f', 2));
      m_sidePredictLowLabel->setToolTip(tr("当前实时价格已跌破预期最低支撑位！"));
    } else {
      setNum(m_sidePredictLowLabel, m_lastPredictLow);
      m_sidePredictLowLabel->setToolTip(QString());
    }
  } else if (hasPredict && predict > 0.0) {
    setNum(m_sidePredictHighLabel, predict);
    if (m_sidePredictLowLabel)
      m_sidePredictLowLabel->setText(QStringLiteral("--.--"));
  } else {
    setNum(m_sidePredictHighLabel, 0);
    setNum(m_sidePredictLowLabel, 0);
  }

  if (m_sideModeLabel) {
    const QString tag = modeTag.isEmpty() ? tr("本地推演") : modeTag;
    m_sideModeLabel->setText(tag);
    m_sideModeLabel->setToolTip(tag);
  }

  // 经典黄金走势策略分析（楔形、三角形、双底双顶、通道等）
  if (m_plotPoints.size() >= 12) {
    std::vector<goldsdk::IntradayPoint> pts;
    pts.reserve(static_cast<size_t>(m_plotPoints.size()));
    for (const auto& p : m_plotPoints) {
      goldsdk::IntradayPoint ip;
      ip.epochMs = p.first.toMSecsSinceEpoch();
      ip.price = p.second;
      pts.push_back(ip);
    }
    goldsdk::PatternConfig pcfg;
    const QString code = currentTypeCode();
    pcfg.isDomesticGold = goldsdk::isDomesticGoldSource(code.toStdString());
    pcfg.feeRate = pcfg.isDomesticGold ? AppSettings::instance().feeRate() : 0.0;
    pcfg.atr = ExtremeDatabase::instance().computeAtr(10, code);
    const auto lastFc = ForecastService::instance().lastForecast();
    if (lastFc.valid && (lastFc.source.isEmpty() || lastFc.source == code)) {
      pcfg.highAlreadyInProb = lastFc.highAlreadyInProb;
      pcfg.lowAlreadyInProb = lastFc.lowAlreadyInProb;
      pcfg.predHigh = lastFc.predHigh;
      pcfg.predLow = lastFc.predLow;
      pcfg.multiDayBias = parseBiasStr(lastFc.multiDayBias);
    }
    const auto pat = goldsdk::ForecastEngine::identifyPattern(pts, pcfg);
    applyFibonacciLines(pat.fib50, pat.fib618);
    if (pat.valid) {
      m_currentPatternText = QString::fromStdString(pat.name);
      if (m_sidePatternLabel) {
        QString color = QStringLiteral("#ffd591"); // 默认温金
        if (pat.bias == "看多突破" || pat.bias == "强烈看多")
          color = QStringLiteral("#ff7875"); // 暖红看多突破
        else if (pat.bias == "看空破位" || pat.bias == "强烈看空")
          color = QStringLiteral("#5cdbd3"); // 绿/青看空破位
        else if (pat.bias.find("变盘") != std::string::npos)
          color = QStringLiteral("#ffc53d"); // 警示橙黄
        else if (pat.bias == "高位蓄势")
          color = QStringLiteral("#ff7875"); // 暖红高位防守/分批卖出
        else if (pat.bias == "低位企稳")
          color = QStringLiteral("#52c41a"); // 翠绿低位防杀跌/关注低吸
        m_sidePatternLabel->setText(QString::fromStdString(pat.name));
        m_sidePatternLabel->setStyleSheet(QStringLiteral("color:%1;font-size:12px;font-weight:bold;").arg(color));
      }
      if (m_sidePatternStrategyLabel) {
        QString desc = QString::fromStdString(pat.strategy);
        if (pat.resistance > 0.0 && pat.support > 0.0) {
          if (pat.bias.find("突破") != std::string::npos || pat.bias == "强烈看多") {
            desc += QStringLiteral("\n[🚀突破目标: %1 | 回踩支撑: %2]").arg(pat.resistance, 0, 'f', 2).arg(pat.support, 0, 'f', 2);
          } else if (pat.bias.find("破位") != std::string::npos || pat.bias.find("跌破") != std::string::npos || pat.bias == "强烈看空") {
            desc += QStringLiteral("\n[⚠️破位目标: %1 | 反弹阻力: %2]").arg(pat.support, 0, 'f', 2).arg(pat.resistance, 0, 'f', 2);
          } else {
            desc += QStringLiteral("\n[关键阻力: %1 | 关键支撑: %2]").arg(pat.resistance, 0, 'f', 2).arg(pat.support, 0, 'f', 2);
          }
        }
        if (pat.fib50 > 0.0 && pat.fib618 > 0.0 && pat.type != goldsdk::PatternType::FibonacciGoldenPocket) {
          desc += QStringLiteral("\n[黄金口袋参考: Fib 50% %1 | Fib 61.8% %2]").arg(pat.fib50, 0, 'f', 2).arg(pat.fib618, 0, 'f', 2);
        }

        const QString code = currentTypeCode();
        const bool isZs = (code == QStringLiteral("zs"));
        const double feeRate = AppSettings::instance().feeRate(); // 0.004 即 0.4%
        if (isZs && current > 0.0) {
          if (pat.bias == "看多突破" || pat.bias == "强烈看多") {
            const double breakEven = current / (1.0 - feeRate);
            const double target = pat.breakoutTarget > current ? pat.breakoutTarget : (pat.resistance > current ? pat.resistance : current * 1.015);
            const double targetNet = target * (1.0 - feeRate);
            const double netProfit = targetNet - current;
            desc += QStringLiteral("\n\n【浙商·买入策略排除0.4%手续费测算】\n"
                                   "• 现价买入成本: %1 元/g\n"
                                   "• 保本卖出价格: %2 元/g (抗费损 +%3 元/g)\n"
                                   "• 目标位(%4)净得: %5 元/g (预计净利: %6%7 元/g)")
                        .arg(current, 0, 'f', 2)
                        .arg(breakEven, 0, 'f', 2)
                        .arg(breakEven - current, 0, 'f', 2)
                        .arg(target, 0, 'f', 2)
                        .arg(targetNet, 0, 'f', 2)
                        .arg(netProfit >= 0.0 ? QStringLiteral("+") : QStringLiteral(""))
                        .arg(netProfit, 0, 'f', 2);
          } else if (pat.bias == "看空破位" || pat.bias == "强烈看空" || pat.bias == "空头蓄势" || pat.bias == "高位蓄势") {
            const double fee = current * feeRate;
            const double net = current - fee;
            desc += QStringLiteral("\n\n【浙商·卖出策略排除0.4%手续费测算】\n"
                                   "• 现价卖出价格: %1 元/g\n"
                                   "• 排除卖出手续费(0.4%): -%2 元/g\n"
                                   "• 预计实际净到手: %3 元/g\n"
                                   "• 建议: 触及高点阻力或破位，逢高分批止盈/减仓防守！")
                        .arg(current, 0, 'f', 2)
                        .arg(fee, 0, 'f', 2)
                        .arg(net, 0, 'f', 2);
          } else if (pat.bias == "低位企稳") {
            const double breakEven = current / (1.0 - feeRate);
            desc += QStringLiteral("\n\n【浙商·低位企稳策略排除0.4%手续费测算】\n"
                                   "• 现价建仓成本: %1 元/g\n"
                                   "• 保本卖出价格: %2 元/g (抗费损 +%3 元/g)\n"
                                   "• 建议: 触及低点支撑需等待右侧企稳确认，切勿逆势抢跑，抗费损空间达标后方可分步建仓！")
                        .arg(current, 0, 'f', 2)
                        .arg(breakEven, 0, 'f', 2)
                        .arg(breakEven - current, 0, 'f', 2);
          }
        }

        if (pat.rrr > 0.0) {
          desc += QStringLiteral("\n\n【实战风控·利益最大化参数】\n"
                                 "• 预期净盈亏比 (RRR): %1:1 (扣费后)\n"
                                 "• 理论净利润空间: %2 元/g")
                      .arg(pat.rrr, 0, 'f', 2)
                      .arg(pat.netReward, 0, 'f', 2);
          if (pat.atrTrailingStop > 0.0) {
            desc += QStringLiteral("\n• 动态 ATR 移动止盈/保盈位: %1 元/g")
                        .arg(pat.atrTrailingStop, 0, 'f', 2);
          }
        }

        m_sidePatternStrategyLabel->setText(desc);
        m_sidePatternStrategyLabel->setToolTip(desc);
      }
    }
  } else {
    applyFibonacciLines(0.0, 0.0);
  }

  // 预测变化时同步刷新图表标题（今高/今低 + 预测高/低 + 形态）
  if (isIntradayMode())
    refreshIntradayTitle();

  updateFeeDisplay(current);
}

void ChartWindow::updateFeeDisplay(double currentPrice)
{
  const QString code = currentTypeCode();
  const bool isZs = (code == QStringLiteral("zs"));
  const double feeRate = AppSettings::instance().feeRate();
  const double feePct = feeRate * 100.0;

  if (currentPrice <= 0.0 && !m_plotPoints.isEmpty()) {
    currentPrice = m_plotPoints.last().second;
  }

  // 1. 侧边栏手续费专属卡片（仅对浙商显示）
  if (m_sideFeeLabel) {
    if (!isZs) {
      m_sideFeeLabel->setVisible(false);
    } else {
      m_sideFeeLabel->setVisible(true);
      if (currentPrice <= 0.0) {
        m_sideFeeLabel->setText(tr("卖出手续费: --/g (%1%)").arg(feePct, 0, 'f', 1));
      } else {
        const double fee = currentPrice * feeRate;
        const double net = currentPrice - fee;
        const QString tip = tr("【浙商银行·积存金交易费率参考】\n"
                               "当前现价: %1 元/g\n"
                               "卖出手续费率: %2%\n"
                               "当前卖出手续费: %3 元/g\n"
                               "预计到手净价: %4 元/g")
                                .arg(currentPrice, 0, 'f', 2)
                                .arg(feePct, 0, 'f', 1)
                                .arg(fee, 0, 'f', 2)
                                .arg(net, 0, 'f', 2);
        m_sideFeeLabel->setText(tr("卖出手续费: %1/g (%2%) · 净得: %3")
                                    .arg(fee, 0, 'f', 2)
                                    .arg(feePct, 0, 'f', 1)
                                    .arg(net, 0, 'f', 2));
        m_sideFeeLabel->setToolTip(tip);
      }
    }
  }

  // 2. 顶部工具栏策略提示徽标（针对买入策略、卖出策略给出鲜明提示，排除浙商0.4%手续费）
  if (m_tbFeeLabel) {
    if (EventCalendar::isEventBlackoutWindow()) {
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(tr("⏳【重磅数据避险静默期】谨防双向插针与价差放大，暂停追单！"));
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#2b2111;"
          "  color:#ffc53d;"
          "  border:1px solid #d48806;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:bold;"
          "}");
      return;
    }

    const auto lastFc = ForecastService::instance().lastForecast();
    goldsdk::PatternResult pat;
    if (m_plotPoints.size() >= 12) {
      std::vector<goldsdk::IntradayPoint> pts;
      pts.reserve(static_cast<size_t>(m_plotPoints.size()));
      for (const auto& p : m_plotPoints) {
        goldsdk::IntradayPoint ip;
        ip.epochMs = p.first.toMSecsSinceEpoch();
        ip.price = p.second;
        pts.push_back(ip);
      }
      goldsdk::PatternConfig pcfg;
      pcfg.isDomesticGold = goldsdk::isDomesticGoldSource(code.toStdString());
      pcfg.feeRate = isZs ? feeRate : 0.0;
      pcfg.atr = ExtremeDatabase::instance().computeAtr(10, code);
      if (lastFc.valid && (lastFc.source.isEmpty() || lastFc.source == code)) {
        pcfg.highAlreadyInProb = lastFc.highAlreadyInProb;
        pcfg.lowAlreadyInProb = lastFc.lowAlreadyInProb;
        pcfg.predHigh = lastFc.predHigh;
        pcfg.predLow = lastFc.predLow;
        pcfg.multiDayBias = parseBiasStr(lastFc.multiDayBias);
      }
      pat = goldsdk::ForecastEngine::identifyPattern(pts, pcfg);
    }

    // 0. 日内极值阻力/支撑一票协同：现价触及高点阻力区时，坚决禁止显示买入策略，必须协同展示分批卖出/止盈防守！
    const bool fcSameSource = lastFc.valid && (lastFc.source.isEmpty() || lastFc.source == code);
    const double predH = fcSameSource ? lastFc.predHigh : 0.0;
    const double predL = fcSameSource ? lastFc.predLow : 0.0;
    const auto sentiment = SentimentService::instance().recentMarketImpact();
    const bool isMacroBear = (fcSameSource && lastFc.multiDayBias.contains(QStringLiteral("空")))
                             || sentiment.bias == QStringLiteral("bearish");
    const bool highAlreadyIn = fcSameSource && (lastFc.highAlreadyInProb >= 0.70
                                                || lastFc.predHighTimeWindow.contains(QStringLiteral("已确立"))
                                                || lastFc.predHighTimeWindow.contains(QStringLiteral("已现")));
    double actLow = 0.0;
    HistoryCache::instance().todayLow(actLow);
    const double curAtr = ExtremeDatabase::instance().computeAtr(10, code);
    const double effAtr = curAtr > 0.1 ? curAtr : (isZs ? qMax(2.0, currentPrice * 0.009) : qMax(15.0, currentPrice * 0.011));
    const double minReboundConfirm = qMax(0.10, effAtr * 0.10);
    const bool isStabilizedFromLow = (actLow > 0.0 && (currentPrice - actLow >= minReboundConfirm));
    const bool touchHigh = (predH > 0.0 && currentPrice >= predH * 0.9985);
    const bool touchLow = (predL > 0.0 && currentPrice <= predL * 1.0015);

    if (touchHigh) {
      const double fee = currentPrice * feeRate;
      const double net = currentPrice - fee;
      QString text;
      if (isZs) {
        text = tr("🎯【触及高点阻力】现价 %1 达推演高点区(%2) · 建议分批卖出/止盈防守 (扣0.4%净得: %3)")
                   .arg(currentPrice, 0, 'f', 2)
                   .arg(predH, 0, 'f', 2)
                   .arg(net, 0, 'f', 2);
      } else {
        text = tr("🎯【触及高点阻力】现价 %1 达推演高点区(%2) · 建议分批卖出/止盈防守")
                   .arg(currentPrice, 0, 'f', 2)
                   .arg(predH, 0, 'f', 2);
      }
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(text);
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#3E1C1F;"
          "  color:#ff7875;"
          "  border:1px solid #a8071a;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:bold;"
          "}"
          "QLabel#tbFeeLabel:hover{"
          "  background:#4d2226;"
          "  border-color:#ff4d4f;"
          "  color:#ffa39e;"
          "}");
      m_tbFeeLabel->setToolTip(
          tr("【🎯 触及高点阻力提示】\n"
             "• 现价：%1 元/g\n"
             "• 推演高点阻力：%2 元/g\n"
             "• 当日高点确立概率：%3%\n"
             "• 操作指引：现价已触及全天推演极值阻力区，上方获利盘与抛压沉重，盈亏比严重倒挂，严禁盲目追多！建议分批逢高止盈落袋。\n"
             "• 排除浙商0.4%手续费后净到手：%4 元/g")
              .arg(currentPrice, 0, 'f', 2)
              .arg(predH, 0, 'f', 2)
              .arg(lastFc.highAlreadyInProb * 100.0, 0, 'f', 0)
              .arg(net, 0, 'f', 2));
      return;
    }

    if (touchLow) {
      const double breakEven = isZs ? (currentPrice / (1.0 - feeRate)) : currentPrice;
      const bool allowLowBuy = !isMacroBear && isStabilizedFromLow;
      QString text;
      if (!allowLowBuy) {
        text = tr("📉【下探低点支撑区】现价 %1 靠推演低点(%2) · %3")
                   .arg(currentPrice, 0, 'f', 2)
                   .arg(predL, 0, 'f', 2)
                   .arg(isMacroBear ? tr("大势偏空/利空承压，等待右侧筑底勿接飞刀") : tr("尚未企稳反弹，耐心等待止跌确认"));
      } else if (isZs) {
        text = tr("🎯【触及低点支撑·已企稳】现价 %1 达推演低点区(%2) · 建议企稳分批建仓 (保本价: %3)")
                   .arg(currentPrice, 0, 'f', 2)
                   .arg(predL, 0, 'f', 2)
                   .arg(breakEven, 0, 'f', 2);
      } else {
        text = tr("🎯【触及低点支撑·已企稳】现价 %1 达推演低点区(%2) · 建议企稳分批建仓")
                   .arg(currentPrice, 0, 'f', 2)
                   .arg(predL, 0, 'f', 2);
      }
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(text);
      m_tbFeeLabel->setStyleSheet(
          allowLowBuy
              ? "QLabel#tbFeeLabel{"
                "  background:#132c1c;"
                "  color:#73d13d;"
                "  border:1px solid #237804;"
                "  border-radius:8px;"
                "  padding:4px 12px;"
                "  font-size:12px;"
                "  font-weight:bold;"
                "}"
                "QLabel#tbFeeLabel:hover{"
                "  background:#1b3d27;"
                "  border-color:#52c41a;"
                "  color:#95de64;"
                "}"
              : "QLabel#tbFeeLabel{"
                "  background:#2b2111;"
                "  color:#ffc53d;"
                "  border:1px solid #d48806;"
                "  border-radius:8px;"
                "  padding:4px 12px;"
                "  font-size:12px;"
                "  font-weight:bold;"
                "}");
      m_tbFeeLabel->setToolTip(
          tr("【🎯 触及低点支撑提示】\n"
             "• 现价：%1 元/g\n"
             "• 推演低点支撑：%2 元/g\n"
             "• 当日低点确立概率：%3%\n"
             "• 操作指引：%4\n"
             "• 保本卖出价：%5 元/g")
              .arg(currentPrice, 0, 'f', 2)
              .arg(predL, 0, 'f', 2)
              .arg(lastFc.lowAlreadyInProb * 100.0, 0, 'f', 0)
              .arg(allowLowBuy
                       ? tr("现价在推演支撑区企稳回升，杀跌动能衰竭，可按风控节奏分批低吸。")
                       : tr("当前处于大周期偏空压制或尚未出现止跌回升确认，严禁盲目左侧接飞刀，耐心等待右侧企稳信号。"))
              .arg(breakEven, 0, 'f', 2));
      return;
    }

    // 只有确认向上突破（且非大周期空头压制、非高点已确立、扣费净利达标）或向下跌破时，才呈现鲜明的买入/卖出触发状态！
    const bool rawBullPat = pat.valid && (pat.bias == "看多突破" || pat.bias == "强烈看多");
    const bool isBuy = rawBullPat && !isMacroBear && !highAlreadyIn && (!isZs || pat.rrr >= 1.4);
    const bool isWeakRebound = rawBullPat && (isMacroBear || highAlreadyIn);
    const bool isSell = pat.valid && (pat.bias == "看空破位" || pat.bias == "强烈看空");

    if (isWeakRebound) {
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(tr("⏳【弱反抽观察·谨防诱多】%1 · 现价 %2").arg(QString::fromStdString(pat.name)).arg(currentPrice, 0, 'f', 2));
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#2b2111;"
          "  color:#ffc53d;"
          "  border:1px solid #d48806;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:bold;"
          "}");
      m_tbFeeLabel->setToolTip(
          tr("【⏳ 逆势/高位弱反抽警示】\n"
             "虽然短线分时呈现【%1】，但大周期处于空头趋势或利空/高点确立压制下，极易形成诱多回落，暂停顺势追买建议！\n"
             "• 现价：%2 元/g")
              .arg(QString::fromStdString(pat.name))
              .arg(currentPrice, 0, 'f', 2));
      return;
    }

    if (isBuy) {
      const double breakEven = isZs ? (currentPrice / (1.0 - feeRate)) : currentPrice;
      const double target = pat.breakoutTarget > currentPrice ? pat.breakoutTarget : (pat.resistance > currentPrice ? pat.resistance : currentPrice * 1.015);
      const double targetNet = isZs ? (target * (1.0 - feeRate)) : target;
      const double netProfit = targetNet - currentPrice;

      QString text;
      if (isZs) {
        text = tr("🟢【买入策略触发】%1 | 保本价: %2 | 目标净得: %3 | RRR: %4:1 | 移动止盈: %5")
                   .arg(QString::fromStdString(pat.name))
                   .arg(breakEven, 0, 'f', 2)
                   .arg(targetNet, 0, 'f', 2)
                   .arg(pat.rrr, 0, 'f', 1)
                   .arg(pat.atrTrailingStop, 0, 'f', 2);
      } else {
        text = tr("🟢【买入策略触发】%1 | 目标: %2 | 支撑: %3 | RRR: %4:1 | 移动止盈: %5")
                   .arg(QString::fromStdString(pat.name))
                   .arg(pat.breakoutTarget > 0.0 ? pat.breakoutTarget : pat.resistance, 0, 'f', 2)
                   .arg(pat.support, 0, 'f', 2)
                   .arg(pat.rrr, 0, 'f', 1)
                   .arg(pat.atrTrailingStop, 0, 'f', 2);
      }
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(text);
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#132c1c;"
          "  color:#73d13d;"
          "  border:1px solid #237804;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:bold;"
          "}"
          "QLabel#tbFeeLabel:hover{"
          "  background:#1b3d27;"
          "  border-color:#52c41a;"
          "  color:#95de64;"
          "}");
      m_tbFeeLabel->setToolTip(
          tr("【🟢 买入策略触发提示】\n"
             "• 形态名称：%1\n"
             "• 多空偏向：%2\n"
             "• 操作指引：%3\n"
             "• 现价：%4 元/g\n"
             "• 排除浙商0.4%卖出手续费保本卖出价：%5 元/g (抗费损 +%6 元/g)\n"
             "• 目标位 %7 排除手续费后预计净到手：%8 元/g (预期净盈: %9%10 元/g)")
              .arg(QString::fromStdString(pat.name))
              .arg(QString::fromStdString(pat.bias))
              .arg(QString::fromStdString(pat.strategy))
              .arg(currentPrice, 0, 'f', 2)
              .arg(breakEven, 0, 'f', 2)
              .arg(breakEven - currentPrice, 0, 'f', 2)
              .arg(target, 0, 'f', 2)
              .arg(targetNet, 0, 'f', 2)
              .arg(netProfit >= 0 ? QStringLiteral("+") : QStringLiteral(""))
              .arg(netProfit, 0, 'f', 2));
    } else if (isSell) {
      const double fee = currentPrice * feeRate;
      const double net = currentPrice - fee;

      QString text;
      if (isZs) {
        text = tr("🔴【卖出策略触发】%1 | 排除0.4%手续费净到手: %2 (扣费-%3)")
                   .arg(QString::fromStdString(pat.name))
                   .arg(net, 0, 'f', 2)
                   .arg(fee, 0, 'f', 2);
      } else {
        text = tr("🔴【卖出策略触发】%1 | 关键阻力: %2 | 破位支撑: %3")
                   .arg(QString::fromStdString(pat.name))
                   .arg(pat.resistance, 0, 'f', 2)
                   .arg(pat.support, 0, 'f', 2);
      }
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(text);
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#2c1314;"
          "  color:#ff7875;"
          "  border:1px solid #a8071a;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:bold;"
          "}"
          "QLabel#tbFeeLabel:hover{"
          "  background:#3e1c1f;"
          "  border-color:#ff4d4f;"
          "  color:#ffa39e;"
          "}");
      m_tbFeeLabel->setToolTip(
          tr("【🔴 卖出策略触发提示】\n"
             "• 形态名称：%1\n"
             "• 多空偏向：%2\n"
             "• 操作指引：%3\n"
             "• 现价：%4 元/g\n"
             "• 排除浙商0.4%卖出手续费金额：-%5 元/g\n"
             "• 预计实际净到手价格：%6 元/g\n"
             "建议按计划逢高分批止盈或破位离场防守！")
              .arg(QString::fromStdString(pat.name))
              .arg(QString::fromStdString(pat.bias))
              .arg(QString::fromStdString(pat.strategy))
              .arg(currentPrice, 0, 'f', 2)
              .arg(fee, 0, 'f', 2)
              .arg(net, 0, 'f', 2));
    } else if (pat.valid) {
      // 处于形态构筑/蓄势整理期，未形成突破前保持沉稳展示，绝不频繁跳动
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(tr("🎯【走势观察】%1 · 现价 %2").arg(QString::fromStdString(pat.name)).arg(currentPrice > 0.0 ? QString::number(currentPrice, 'f', 2) : tr("--")));
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#1f1d16;"
          "  color:#ffd591;"
          "  border:1px solid #874d00;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:600;"
          "}"
          "QLabel#tbFeeLabel:hover{"
          "  background:#2b261a;"
          "  border-color:#d48806;"
          "  color:#ffe58f;"
          "}");
      m_tbFeeLabel->setToolTip(
          tr("【🎯 当前走势形态与策略观察】\n"
             "• 形态名称：%1\n"
             "• 当前状态：%2\n"
             "• 操作建议：%3\n"
             "• 现价：%4 元/g\n"
             "• 阻力位：%5 | 支撑位：%6\n"
             "（形态正在构筑蓄势中，尚未形成确定性突破，建议维持观望。）")
              .arg(QString::fromStdString(pat.name))
              .arg(QString::fromStdString(pat.bias))
              .arg(QString::fromStdString(pat.strategy))
              .arg(currentPrice, 0, 'f', 2)
              .arg(pat.resistance, 0, 'f', 2)
              .arg(pat.support, 0, 'f', 2));
    } else {
      m_tbFeeLabel->setVisible(true);
      m_tbFeeLabel->setText(tr("🎯【策略提示】震荡整理观望 · 现价 %1").arg(currentPrice > 0.0 ? QString::number(currentPrice, 'f', 2) : tr("--")));
      m_tbFeeLabel->setStyleSheet(
          "QLabel#tbFeeLabel{"
          "  background:#1a1d24;"
          "  color:#8c9ba5;"
          "  border:1px solid #2a3347;"
          "  border-radius:8px;"
          "  padding:4px 12px;"
          "  font-size:12px;"
          "  font-weight:500;"
          "}"
          "QLabel#tbFeeLabel:hover{"
          "  background:#232731;"
          "  border-color:#3e4a61;"
          "  color:#a5b5c3;"
          "}");
      m_tbFeeLabel->setToolTip(tr("【🎯 当前走势策略参考】\n现价处于日内震荡整理区间，暂无明确形态突破或破位买卖策略，建议维持现有仓位观望。"));
    }
  }
}

void ChartWindow::refreshIntradayTitle()
{
  if (!m_chart || !isIntradayMode())
    return;
  double high = 0.0, low = 0.0;
  HistoryCache::instance().todayHigh(high);
  HistoryCache::instance().todayLow(low);
  const QString typeName =
      currentTypeCode() == QStringLiteral("gj")
          ? tr("伦敦金")
          : (currentTypeCode() == QStringLiteral("ms") ? tr("民生") : tr("浙商"));
  const int n = m_plotPoints.size();
  QString predText;
  if (m_hasPredict && m_lastPredictHigh > 0.0 && m_lastPredictLow > 0.0) {
    const double curPrice = m_plotPoints.isEmpty() ? 0.0 : m_plotPoints.last().second;
    QString breachNote;
    if (curPrice > 0.0 && curPrice < m_lastPredictLow) {
      breachNote = tr(" ⚠️破预低");
    } else if (curPrice > 0.0 && curPrice > m_lastPredictHigh) {
      breachNote = tr(" 🚀破预高");
    }
    predText = tr("  |  预高: %1 | 预低: %2%3")
                   .arg(m_lastPredictHigh, 0, 'f', 2)
                   .arg(m_lastPredictLow, 0, 'f', 2)
                   .arg(breachNote);
  }
  QString patternNote = m_currentPatternText.isEmpty() ? QString() : tr("  |  形态: %1").arg(m_currentPatternText);
  m_chart->setTitle(tr("%1 · 今日分时（%2点）  今高: %3 | 今低: %4%5%6")
                        .arg(typeName)
                        .arg(n)
                        .arg(high, 0, 'f', 2)
                        .arg(low, 0, 'f', 2)
                        .arg(predText)
                        .arg(patternNote));
}

void ChartWindow::applyLocalForecastLines(double predHigh, double predLow)
{
  if (m_forecastSeries) {
    m_forecastSeries->clear();
    const QDateTime t0 = QDateTime(QDate::currentDate(), QTime(0, 0));
    const QDateTime t1 = QDateTime(QDate::currentDate(), QTime(23, 59, 59));
    m_forecastSeries->append(t0.toMSecsSinceEpoch(), predHigh);
    m_forecastSeries->append(t1.toMSecsSinceEpoch(), predHigh);
  }
  if (m_forecastLowSeries) {
    m_forecastLowSeries->clear();
    const QDateTime t0 = QDateTime(QDate::currentDate(), QTime(0, 0));
    const QDateTime t1 = QDateTime(QDate::currentDate(), QTime(23, 59, 59));
    m_forecastLowSeries->append(t0.toMSecsSinceEpoch(), predLow);
    m_forecastLowSeries->append(t1.toMSecsSinceEpoch(), predLow);
  }
}

void ChartWindow::applyFibonacciLines(double fib50, double fib618)
{
  if (!m_fib50Series || !m_fib618Series)
    return;
  m_fib50Series->clear();
  m_fib618Series->clear();
  if (fib50 <= 0.0 || fib618 <= 0.0 || !isIntradayMode()) {
    m_fib50Series->setVisible(false);
    m_fib618Series->setVisible(false);
    return;
  }
  const QDateTime t0 = QDateTime(QDate::currentDate(), QTime(0, 0));
  const QDateTime t1 = QDateTime(QDate::currentDate(), QTime(23, 59, 59));
  m_fib50Series->append(t0.toMSecsSinceEpoch(), fib50);
  m_fib50Series->append(t1.toMSecsSinceEpoch(), fib50);
  m_fib618Series->append(t0.toMSecsSinceEpoch(), fib618);
  m_fib618Series->append(t1.toMSecsSinceEpoch(), fib618);
  m_fib50Series->setVisible(true);
  m_fib618Series->setVisible(true);
}

void ChartWindow::onForecastServiceUpdated(const ForecastResult& res)
{
    if (!res.valid)
        return;

    m_lastPredictHigh = res.predHigh;
    m_lastPredictLow = res.predLow;
    m_lastPredictPrice = res.predHigh;
    m_hasPredict = true;
    m_forecastModeTag = res.modeTag;
    m_lastForecastMs = res.timestamp.toMSecsSinceEpoch();

    applyLocalForecastLines(res.predHigh, res.predLow);

    if (m_sidePredictHighLabel)
        m_sidePredictHighLabel->setText(QString::number(res.predHigh, 'f', 2));
    if (m_sidePredictLowLabel)
        m_sidePredictLowLabel->setText(QString::number(res.predLow, 'f', 2));
    if (m_sideModeLabel)
        m_sideModeLabel->setText(res.modeTag.isEmpty() ? tr("AI推演") : res.modeTag);
    if (m_sidePredictHighTimeLabel) {
        const QString ht = ForecastService::normalizeTo24HourTime(res.predHighTimeWindow);
        m_sidePredictHighTimeLabel->setText(ht);
        m_sidePredictHighTimeLabel->setToolTip(ht);
    }
    if (m_sidePredictLowTimeLabel) {
        const QString lt = ForecastService::normalizeTo24HourTime(res.predLowTimeWindow);
        m_sidePredictLowTimeLabel->setText(lt);
        m_sidePredictLowTimeLabel->setToolTip(lt);
    }
    if (m_sideCatalystLabel) {
        const QString cat = res.keyCatalyst.isEmpty() ? res.scenario : res.keyCatalyst;
        QString displayCat = cat.trimmed();
        if (displayCat.length() > 65) {
            displayCat = displayCat.left(62) + QStringLiteral("...");
        }
        m_sideCatalystLabel->setText(displayCat.isEmpty() ? QStringLiteral("—") : displayCat);
        m_sideCatalystLabel->setToolTip(res.scenario.isEmpty() ? cat : (cat + QStringLiteral("\n演变: ") + res.scenario));
    }
    if (m_sideTrendLabel) {
        QString trend = res.multiDayBias.isEmpty() ? res.bias : res.multiDayBias;
        if (res.highAlreadyInProb >= 0.65) {
            trend += QStringLiteral(" · 高点已现%1%").arg(res.highAlreadyInProb * 100.0, 0, 'f', 0);
        } else if (res.lowAlreadyInProb >= 0.65) {
            trend += QStringLiteral(" · 低点企稳%1%").arg(res.lowAlreadyInProb * 100.0, 0, 'f', 0);
        } else if (res.peakWindowProb > 0.0) {
            trend += QStringLiteral(" · 冲高%1%").arg(res.peakWindowProb * 100.0, 0, 'f', 0);
        }
        m_sideTrendLabel->setText(trend);
        m_sideTrendLabel->setToolTip(
            tr("多日:%1\n高点窗:%2\n已现概率:%3% 剩余上行:%4 置信:%5%")
                .arg(res.multiDayBias.isEmpty() ? res.bias : res.multiDayBias)
                .arg(res.predHighTimeWindow)
                .arg(res.highAlreadyInProb * 100.0, 0, 'f', 0)
                .arg(res.remainingUpside, 0, 'f', 2)
                .arg(res.confidence * 100.0, 0, 'f', 0));
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool shouldAppendList = (m_lastListLogMs == 0)
                                  || ((nowMs - m_lastListLogMs) >= 1200000LL)
                                  || (qAbs(res.predHigh - m_lastListPredHigh) >= 0.30)
                                  || (qAbs(res.predLow - m_lastListPredLow) >= 0.30)
                                  || (res.predHighTimeWindow != m_lastListHighTime)
                                  || (res.predLowTimeWindow != m_lastListLowTime);
    if (shouldAppendList) {
        appendForecastHistoryItem(res.timestamp, res.modeTag, res.brief, res.predHigh, res.predLow,
                                  res.predHighTimeWindow, res.predLowTimeWindow, res.keyCatalyst);
        m_lastListLogMs = nowMs;
        m_lastListPredHigh = res.predHigh;
        m_lastListPredLow = res.predLow;
        m_lastListHighTime = res.predHighTimeWindow;
        m_lastListLowTime = res.predLowTimeWindow;
    }

    double high = 0.0, low = 0.0;
    HistoryCache::instance().todayHigh(high);
    HistoryCache::instance().todayLow(low);
    const double cur = m_plotPoints.isEmpty() ? 0.0 : m_plotPoints.last().second;
    updateSidePanelValues(cur, res.predHigh, true, high, low, res.modeTag);
}

void ChartWindow::updateHighLowMarkers() {
  m_highSeries->clear();
  m_lowSeries->clear();

  if (m_plotPoints.isEmpty() || !m_chart)
    return;

  // 与 updateSeries 相同：在分时点序列上找极值，保证与折线拐点重合
  int highIdx = 0, lowIdx = 0;
  for (int i = 1; i < m_plotPoints.size(); ++i) {
    const double v = m_plotPoints.at(i).second;
    if (v > m_plotPoints.at(highIdx).second)
      highIdx = i;
    if (v < m_plotPoints.at(lowIdx).second)
      lowIdx = i;
  }

  const auto &hp = m_plotPoints.at(highIdx);
  const auto &lp = m_plotPoints.at(lowIdx);
  const qreal hx = static_cast<qreal>(hp.first.toMSecsSinceEpoch());
  const qreal lx = static_cast<qreal>(lp.first.toMSecsSinceEpoch());
  m_highSeries->append(hx, hp.second);
  m_lowSeries->append(lx, lp.second);

  // 坐标轴在 setupChart 已绑定，勿重复 attach（会刷屏警告）
  m_highSeries->setVisible(true);
  m_lowSeries->setVisible(true);

  // 侧栏高低与标记同源（分时点极值），避免与 HistoryCache 时间轴不一致
  const double cur = m_plotPoints.last().second;
  updateSidePanelValues(cur, m_lastPredictPrice, m_hasPredict, hp.second,
                        lp.second, m_forecastModeTag);
}

void ChartWindow::updateCurrentMarker() {
  if (!m_currentSeries || m_plotPoints.isEmpty() || !m_chart || !isIntradayMode())
    return;

  const auto &cur = m_plotPoints.last();
  const qint64 x = cur.first.toMSecsSinceEpoch();
  const double y = cur.second;

  m_markerXMs = x;
  m_targetY = y;
  m_smoothY = y;
  m_hasMarker = true;
  if (m_series)
    m_seriesLastIndex = m_series->count() - 1;

  setCurrentMarker(x, y, true);
}

void ChartWindow::fetchChartFromApi() {
  if (m_loading)
    return;
  if (m_pendingChart) {
    m_pendingChart->abort();
    m_pendingChart->deleteLater();
    m_pendingChart.clear();
  }

  m_loading = true;
  m_chart->setTitle(tr("正在加载分时数据…"));

  fetchSecondaryChartFromApi();

  const QUrl url(
      AppSettings::instance().chartUrl()
          .arg(currentTypeCode()));
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("GoldPriceBarLite/0.1.6"));
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                       QNetworkRequest::AlwaysNetwork);
  request.setTransferTimeout(12000);

  QNetworkReply *reply = m_network->get(request);
  m_pendingChart = reply;
  connect(reply, &QNetworkReply::finished, this,
          [this, reply]() { onChartReplyFinished(reply); });
}

void ChartWindow::fetchSecondaryChartFromApi() {
  if (m_pendingSecondaryChart) {
    m_pendingSecondaryChart->abort();
    m_pendingSecondaryChart->deleteLater();
    m_pendingSecondaryChart.clear();
  }

  const QString prim = currentTypeCode();
  const QString secCode = (prim == QStringLiteral("gj") || prim == QStringLiteral("xau"))
                              ? QStringLiteral("zs")
                              : QStringLiteral("gj");

  const QUrl url(AppSettings::instance().chartUrl().arg(secCode));
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("GoldPriceBarLite/1.3.10"));
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                       QNetworkRequest::AlwaysNetwork);
  request.setTransferTimeout(12000);

  QNetworkReply *reply = m_network->get(request);
  m_pendingSecondaryChart = reply;
  connect(reply, &QNetworkReply::finished, this,
          [this, reply]() { onSecondaryChartReplyFinished(reply); });
}

void ChartWindow::onSecondaryChartReplyFinished(QNetworkReply *reply) {
  if (m_pendingSecondaryChart.data() == reply)
    m_pendingSecondaryChart.clear();
  if (!reply)
    return;

  if (reply->error() != QNetworkReply::NoError) {
    reply->deleteLater();
    return;
  }

  const QByteArray raw = reply->readAll();
  reply->deleteLater();

  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject())
    return;

  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("code")).toInt() != 200)
    return;

  const QJsonArray arr = root.value(QStringLiteral("data")).toArray();
  QVector<QPair<QDateTime, double>> secPoints;
  secPoints.reserve(arr.size());
  const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
  for (const QJsonValue &v : arr) {
    if (!v.isObject())
      continue;
    const QJsonObject o = v.toObject();
    const qint64 t =
        static_cast<qint64>(o.value(QStringLiteral("t")).toDouble());
    const double p = o.value(QStringLiteral("p")).toDouble();
    if (t > 0 && t <= nowSec + 60 && p > 0.0)
      secPoints.append({QDateTime::fromSecsSinceEpoch(t), p});
  }

  if (!secPoints.isEmpty()) {
    std::sort(secPoints.begin(), secPoints.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    m_secondaryPlotPoints = secPoints;
    m_lastCounterpartPrice = secPoints.last().second;
  }
}

void ChartWindow::onSecondaryPriceUpdated(double price) {
  if (price <= 0.0)
    return;
  m_lastCounterpartPrice = price;
  if (!isVisible())
    return;
  const QDateTime now = QDateTime::currentDateTime();
  if (m_secondaryPlotPoints.isEmpty() || m_secondaryPlotPoints.last().first.secsTo(now) >= 10) {
    m_secondaryPlotPoints.append({now, price});
    if (m_secondaryPlotPoints.size() > 4000) {
      m_secondaryPlotPoints = m_secondaryPlotPoints.mid(m_secondaryPlotPoints.size() - 2000);
    }
  } else {
    m_secondaryPlotPoints.last() = {now, price};
  }
}

void ChartWindow::onChartReplyFinished(QNetworkReply *reply) {
  m_loading = false;
  if (m_pendingChart.data() == reply)
    m_pendingChart.clear();

  if (reply->error() != QNetworkReply::NoError) {
    if (reply->error() != QNetworkReply::OperationCanceledError) {
      m_chart->setTitle(tr("分时加载失败：%1").arg(reply->errorString()));
      updateSeries();
    }
    reply->deleteLater();
    return;
  }

  const QByteArray raw = reply->readAll();
  reply->deleteLater();

  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    m_chart->setTitle(tr("分时数据解析失败"));
    updateSeries();
    return;
  }

  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("code")).toInt() != 200) {
    m_chart->setTitle(tr("分时接口返回错误"));
    updateSeries();
    return;
  }

  const QJsonArray arr = root.value(QStringLiteral("data")).toArray();
  QVector<QPair<qint64, double>> chartPoints;
  chartPoints.reserve(arr.size());
  const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
  for (const QJsonValue &v : arr) {
    if (!v.isObject())
      continue;
    const QJsonObject o = v.toObject();
    const qint64 t =
        static_cast<qint64>(o.value(QStringLiteral("t")).toDouble());
    const double p = o.value(QStringLiteral("p")).toDouble();
    if (t > 0 && t <= nowSec + 60 && p > 0.0)
      chartPoints.append({t, p});
  }

  if (!chartPoints.isEmpty()) {
    HistoryCache::instance().replaceFromChart(chartPoints);
    ExtremeDatabase::instance().refreshDailyBarFromPoints(
        QDate::currentDate(), currentTypeCode(), chartPoints);
    HistoryCache::instance().persistExtremesToDb(currentTypeCode());
  } else {
    m_chart->setTitle(tr("分时数据为空"));
  }
  updateSeries();
}

void ChartWindow::updateSeries() {
  if (!m_chart || !m_series || !m_axisX || !m_axisY) {
    Logger::warn(QStringLiteral("updateSeries: chart not ready"));
    return;
  }
  m_lastRedraw.restart();
  m_series->clear();
  hideCrosshair();

  m_plotPoints = HistoryCache::instance().todayPoints();
  if (m_plotPoints.isEmpty()) {
    m_chart->setTitle(tr("今日分时（暂无数据）"));
    const QDateTime now = QDateTime::currentDateTime();
    m_axisX->setRange(QDateTime(QDate::currentDate(), QTime(0, 0)),
                      now.addSecs(3600));
    m_axisY->setRange(900.0, 1100.0);
    if (m_forecastSeries) m_forecastSeries->clear();
    if (m_forecastLowSeries) m_forecastLowSeries->clear();
    if (m_fib50Series) { m_fib50Series->clear(); m_fib50Series->setVisible(false); }
    if (m_fib618Series) { m_fib618Series->clear(); m_fib618Series->setVisible(false); }
    m_currentSeries->clear();
    m_highSeries->clear();
    m_lowSeries->clear();
    if (m_ma5Series) m_ma5Series->clear();
    if (m_ma10Series) m_ma10Series->clear();
    if (m_ma20Series) m_ma20Series->clear();
    if (m_yesterdaySeries) m_yesterdaySeries->clear();
    return;
  }

  const int n = m_plotPoints.size();

  // 以中位价为基准剔除异常点（单位混入 USD/oz 或错误点会导致 605~1238 把分时压成一条线）
  QVector<double> vals;
  vals.reserve(n);
  for (const auto& pt : m_plotPoints) {
    if (pt.second > 0.0)
      vals.append(pt.second);
  }
  std::sort(vals.begin(), vals.end());
  const double median = vals.isEmpty() ? 0.0 : vals.at(vals.size() / 2);
  auto inBand = [median](double v) {
    if (v <= 0.0 || median <= 0.0)
      return false;
    // 积存金日内波幅通常很小；硬限制 ±8%，再加绝对下限
    const double lo = median * 0.92;
    const double hi = median * 1.08;
    return v >= lo && v <= hi;
  };

  // 全量数据上的真实最高/最低（仅统计带内点）
  int highIdx = -1;
  int lowIdx = -1;
  for (int i = 0; i < n; ++i) {
    const double v = m_plotPoints.at(i).second;
    if (!inBand(v))
      continue;
    if (highIdx < 0 || v > m_plotPoints.at(highIdx).second)
      highIdx = i;
    if (lowIdx < 0 || v < m_plotPoints.at(lowIdx).second)
      lowIdx = i;
  }
  if (highIdx < 0) {
    highIdx = 0;
    lowIdx = 0;
    for (int i = 1; i < n; ++i) {
      if (m_plotPoints.at(i).second > m_plotPoints.at(highIdx).second)
        highIdx = i;
      if (m_plotPoints.at(i).second < m_plotPoints.at(lowIdx).second)
        lowIdx = i;
    }
  }

  qreal minPrice = m_plotPoints.at(lowIdx).second;
  qreal maxPrice = m_plotPoints.at(highIdx).second;

  int step = 1;
  if (n > 1000)
    step = n / 500;
  else if (n > 500)
    step = 2;

  // 降采样时强制保留最高/最低点
  QSet<int> keep;
  keep.reserve(n / step + 8);
  for (int i = 0; i < n; i += step) {
    if (inBand(m_plotPoints.at(i).second) || i == 0 || i == n - 1)
      keep.insert(i);
  }
  keep.insert(n - 1);
  keep.insert(highIdx);
  keep.insert(lowIdx);
  QList<int> order = keep.values();
  std::sort(order.begin(), order.end());
  for (int i : order) {
    const auto& pt = m_plotPoints.at(i);
    m_series->append(pt.first.toMSecsSinceEpoch(), pt.second);
  }

  // 预测仅在贴近分时带内时纳入 Y 轴（防止离谱预测撑轴）
  double ph = 0.0, pl = 0.0;
  if (computeDayRangeForecast(ph, pl)) {
    const double span = qMax(0.5, maxPrice - minPrice);
    const double pad = qMax(span * 0.5, median * 0.01);
    if (pl >= minPrice - pad && pl <= maxPrice + pad)
      minPrice = qMin(minPrice, static_cast<qreal>(pl));
    if (ph >= minPrice - pad && ph <= maxPrice + pad)
      maxPrice = qMax(maxPrice, static_cast<qreal>(ph));
  }
  // 若已有侧栏预测值，同样做带内裁剪
  if (m_hasPredict) {
    const double span = qMax(0.5, maxPrice - minPrice);
    const double pad = qMax(span * 0.5, median * 0.01);
    if (m_lastPredictLow > 0 && m_lastPredictLow >= minPrice - pad
        && m_lastPredictLow <= maxPrice + pad)
      minPrice = qMin(minPrice, static_cast<qreal>(m_lastPredictLow));
    if (m_lastPredictHigh > 0 && m_lastPredictHigh >= minPrice - pad
        && m_lastPredictHigh <= maxPrice + pad)
      maxPrice = qMax(maxPrice, static_cast<qreal>(m_lastPredictHigh));
  }

  m_userZoomedX = false;
  if (m_isCompactView) {
    applyFitDataRange();
  } else {
    applyIntradaySpanRange();
  }

  double high = 0.0, low = 0.0;
  HistoryCache::instance().todayHigh(high);
  HistoryCache::instance().todayLow(low);

  refreshIntradayTitle();
  reloadForecastHistory();

  updateMovingAverages();
  updateYesterdayOverlay();
  updateCurrentMarker();

  QTimer::singleShot(50, this, [this]() {
    if (!isVisible())
      return;
    updateForecast();
    updateHighLowMarkers();
    updateCurrentMarker();
    updateMovingAverages();
  });
}

void ChartWindow::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  updateDaySeparators();
  // 尺寸变化后仅刷新侧栏数值，避免依赖浮动坐标
  if (!m_plotPoints.isEmpty()) {
    double high = 0.0, low = 0.0;
    HistoryCache::instance().todayHigh(high);
    HistoryCache::instance().todayLow(low);
    updateSidePanelValues(m_plotPoints.last().second, m_lastPredictPrice,
                          m_hasPredict, high, low, m_forecastModeTag);
  }
}

void ChartWindow::closeEvent(QCloseEvent *event) {
  if (m_clockTimer) m_clockTimer->stop();
  if (m_smoothTimer) m_smoothTimer->stop();
  if (m_pulseTimer) m_pulseTimer->stop();
  if (m_pendingChart) {
    m_pendingChart->disconnect(this);
    m_pendingChart->abort();
    m_pendingChart->deleteLater();
    m_pendingChart.clear();
  }
  if (m_pendingSecondaryChart) {
    m_pendingSecondaryChart->disconnect(this);
    m_pendingSecondaryChart->abort();
    m_pendingSecondaryChart->deleteLater();
    m_pendingSecondaryChart.clear();
  }
  m_loading = false;
  QWidget::closeEvent(event);
}

void ChartWindow::fillPeriodCombo()
{
    // 周期下拉在构造时已填充（今日 / 按日期）
}

bool ChartWindow::isIntradayMode() const
{
    if (!m_periodCombo)
        return true;
    const int val = m_periodCombo->currentData().toInt();
    if (val == 0 || val == 3 || val == 5)
        return true;
    if (m_dateFromEdit && m_dateToEdit
        && m_dateFromEdit->date() == m_dateToEdit->date())
        return true;
    return false;
}

bool ChartWindow::isTodayIntradayMode() const
{
    if (!m_periodCombo)
        return true;
    if (m_periodCombo->currentData().toInt() == 0)
        return true;
    if (m_dateFromEdit && m_dateToEdit
        && m_dateFromEdit->date() == m_dateToEdit->date()
        && m_dateFromEdit->date() == QDate::currentDate())
        return true;
    return false;
}

bool ChartWindow::isMultiDayIntradayMode() const
{
    if (!m_periodCombo)
        return false;
    const int val = m_periodCombo->currentData().toInt();
    return (val == 3 || val == 5);
}

int ChartWindow::multiDayCount() const
{
    if (!m_periodCombo)
        return 0;
    const int val = m_periodCombo->currentData().toInt();
    return (val == 3 || val == 5) ? val : 0;
}

void ChartWindow::setForecastVisible(bool on)
{
    if (m_forecastSeries)
        m_forecastSeries->setVisible(on);
    if (m_forecastLowSeries)
        m_forecastLowSeries->setVisible(on);
    if (m_fib50Series)
        m_fib50Series->setVisible(on && m_fib50Series->count() > 0);
    if (m_fib618Series)
        m_fib618Series->setVisible(on && m_fib618Series->count() > 0);
    if (m_currentSeries)
        m_currentSeries->setVisible(on);
}

int ChartWindow::targetOverlayDays() const
{
    if (!m_periodCombo)
        return 2;
    const int val = m_periodCombo->currentData().toInt();
    if (val == 3) return 3;
    if (val == 5) return 5;
    if (val == 0) return 2; // 默认只显示今/昨日两日的
    return 1;
}

void ChartWindow::onPeriodChanged(int)
{
    const int pVal = m_periodCombo ? m_periodCombo->currentData().toInt() : 0;
    const bool custom = (pVal == 1);
    if (m_dateFromEdit)
        m_dateFromEdit->setEnabled(custom);
    if (m_dateToEdit)
        m_dateToEdit->setEnabled(custom);
    if (m_queryPeriodBtn)
        m_queryPeriodBtn->setEnabled(custom);
    if (m_spanCombo)
        m_spanCombo->setEnabled(isIntradayMode());

    if (pVal == 0) {
        if (m_dateFromEdit)
            m_dateFromEdit->setDate(QDate::currentDate());
        if (m_dateToEdit)
            m_dateToEdit->setDate(QDate::currentDate());
        setWindowTitle(tr("今日分时走势（含昨日形态同刻对比）"));
        setForecastVisible(true);
        if (m_axisX) {
            m_axisX->setFormat(QStringLiteral("HH:mm"));
            m_axisX->setTickCount(7);
        }
        clearDaySeparators();
        fetchChartFromApi();
    } else if (pVal == 3 || pVal == 5) {
        if (m_dateFromEdit)
            m_dateFromEdit->setDate(QDate::currentDate());
        if (m_dateToEdit)
            m_dateToEdit->setDate(QDate::currentDate());
        setWindowTitle(tr("近 %1 日分时形态同刻对比").arg(pVal));
        setForecastVisible(false);
        if (m_axisX) {
            m_axisX->setFormat(QStringLiteral("HH:mm"));
            m_axisX->setTickCount(7);
        }
        clearDaySeparators();
        updateIntradayOverlay();
    } else {
        clearDaySeparators();
    }
}

void ChartWindow::applyPeriodSelection()
{
    if (!m_dateFromEdit || !m_dateToEdit)
        return;
    QDate from = m_dateFromEdit->date();
    QDate to = m_dateToEdit->date();
    if (!from.isValid() || !to.isValid())
        return;
    if (to < from)
        qSwap(from, to);
    if (m_spanCombo)
        m_spanCombo->setEnabled(from == to);
    // 最小 1 天（同一天）
    if (from == to) {
        setForecastVisible(from == QDate::currentDate());
        if (m_axisX)
            m_axisX->setFormat(QStringLiteral("HH:mm"));
        loadIntradayForDate(from);
    } else {
        setForecastVisible(false);
        if (m_axisX)
            m_axisX->setFormat(QStringLiteral("MM-dd"));
        loadDailyRange(from, to);
    }
}

void ChartWindow::loadIntradayForDate(const QDate& day)
{
    if (!day.isValid() || !m_series)
        return;
    setWindowTitle(tr("%1 分时").arg(day.toString(QStringLiteral("yyyy-MM-dd"))));

    m_series->clear();
    if (m_forecastSeries) m_forecastSeries->clear();
    if (m_forecastLowSeries) m_forecastLowSeries->clear();
    if (m_fib50Series) { m_fib50Series->clear(); m_fib50Series->setVisible(false); }
    if (m_fib618Series) { m_fib618Series->clear(); m_fib618Series->setVisible(false); }
    if (m_currentSeries) m_currentSeries->clear();
    if (m_highSeries) m_highSeries->clear();
    if (m_lowSeries) m_lowSeries->clear();
    hideCrosshair();
    m_hasPredict = false;

    if (day == QDate::currentDate()) {
        fetchChartFromApi();
        return;
    }

    const QString primCode = currentTypeCode();
    const QString secCode = (primCode == QStringLiteral("gj") || primCode == QStringLiteral("xau"))
                                ? QStringLiteral("zs")
                                : QStringLiteral("gj");
    m_secondaryPlotPoints = ExtremeDatabase::instance().loadIntradaySamples(day, secCode);
    if (!m_secondaryPlotPoints.isEmpty()) {
        std::sort(m_secondaryPlotPoints.begin(), m_secondaryPlotPoints.end(),
                  [](const auto &a, const auto &b) { return a.first < b.first; });
        m_lastCounterpartPrice = m_secondaryPlotPoints.last().second;
    } else {
        m_secondaryPlotPoints.clear();
    }

    auto raw = ExtremeDatabase::instance().loadIntradaySamples(day, currentTypeCode());
    if (raw.isEmpty())
        raw = ExtremeDatabase::instance().loadIntradaySamples(day, QStringLiteral("zs"));
    if (raw.isEmpty())
        raw = ExtremeDatabase::instance().loadIntradaySamples(day, QStringLiteral("gj"));

    if (raw.isEmpty()) {
        if (m_chart)
            m_chart->setTitle(
                tr("%1 · 无本地分时样本\n"
                   "（仅软件运行期间写入；公开接口无法补历史分钟线）")
                    .arg(day.toString(QStringLiteral("yyyy-MM-dd"))));
        if (m_axisX)
            m_axisX->setRange(QDateTime(day, QTime(0, 0)), QDateTime(day, QTime(23, 59)));
        updateSidePanelValues(0, 0, false, 0, 0, tr("无数据"));
        return;
    }

    // 先找真实高低，再按分钟桶降采样，避免点过密
    int rawHi = 0, rawLo = 0;
    for (int i = 1; i < raw.size(); ++i) {
        if (raw.at(i).second > raw.at(rawHi).second)
            rawHi = i;
        if (raw.at(i).second < raw.at(rawLo).second)
            rawLo = i;
    }
    const double dayHigh = raw.at(rawHi).second;
    const double dayLow = raw.at(rawLo).second;
    const QDateTime tFirst = raw.first().first;
    const QDateTime tLast = raw.last().first;

    QVector<QPair<QDateTime, double>> sampled;
    sampled.reserve(qMin(raw.size(), 500));
    QString lastMinuteKey;
    for (int i = 0; i < raw.size(); ++i) {
        const auto& pt = raw.at(i);
        const QString mk = pt.first.toString(QStringLiteral("HH:mm"));
        const bool force = (i == rawHi || i == rawLo || i == 0 || i == raw.size() - 1);
        if (force || mk != lastMinuteKey) {
            sampled.append(pt);
            lastMinuteKey = mk;
        } else {
            // 同分钟保留最新价
            sampled.last() = pt;
            if (i == rawHi || i == rawLo)
                sampled.last() = pt;
        }
    }
    // 再二次抽稀到约 400 点
    m_plotPoints.clear();
    if (sampled.size() <= 400) {
        m_plotPoints = sampled;
    } else {
        const int step = sampled.size() / 400 + 1;
        for (int i = 0; i < sampled.size(); i += step)
            m_plotPoints.append(sampled.at(i));
        if (m_plotPoints.isEmpty() || m_plotPoints.last().first != sampled.last().first)
            m_plotPoints.append(sampled.last());
        // 强制保留高低点
        auto hasNear = [&](const QDateTime& ts, double price) {
            for (const auto& p : m_plotPoints) {
                if (p.first == ts || (qAbs(p.second - price) < 1e-6
                                      && qAbs(p.first.secsTo(ts)) < 120))
                    return true;
            }
            return false;
        };
        if (!hasNear(raw.at(rawHi).first, dayHigh))
            m_plotPoints.append(raw.at(rawHi));
        if (!hasNear(raw.at(rawLo).first, dayLow))
            m_plotPoints.append(raw.at(rawLo));
        std::sort(m_plotPoints.begin(), m_plotPoints.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
    }

    int hiIdx = 0, loIdx = 0;
    for (int i = 0; i < m_plotPoints.size(); ++i) {
        m_series->append(m_plotPoints.at(i).first.toMSecsSinceEpoch(),
                         m_plotPoints.at(i).second);
        if (m_plotPoints.at(i).second > m_plotPoints.at(hiIdx).second)
            hiIdx = i;
        if (m_plotPoints.at(i).second < m_plotPoints.at(loIdx).second)
            loIdx = i;
    }
    const double hi = m_plotPoints.at(hiIdx).second;
    const double lo = m_plotPoints.at(loIdx).second;
    const double margin = qMax(0.5, (hi - lo) * 0.12);
    if (m_axisY)
        m_axisY->setRange(lo - margin, hi + margin);

    if (m_highSeries) {
        m_highSeries->append(m_plotPoints.at(hiIdx).first.toMSecsSinceEpoch(), hi);
        m_highSeries->setVisible(true);
    }
    if (m_lowSeries) {
        m_lowSeries->append(m_plotPoints.at(loIdx).first.toMSecsSinceEpoch(), lo);
        m_lowSeries->setVisible(true);
    }

    // 时间轴：按实际采样起止，略留边距（不是强制 0～24 点空白）
    if (m_axisX) {
        const QDateTime x0 = tFirst.addSecs(-300);
        const QDateTime x1 = tLast.addSecs(300);
        m_axisX->setRange(x0, x1);
        m_axisX->setFormat(QStringLiteral("HH:mm"));
        m_defaultMinX = x0;
        m_defaultMaxX = x1;
    }

    const QString span = tr("%1–%2")
                             .arg(tFirst.toString(QStringLiteral("HH:mm")))
                             .arg(tLast.toString(QStringLiteral("HH:mm")));
    if (m_chart)
        m_chart->setTitle(
            tr("%1 本地分时  %2  （原始%3点→显示%4点）  高 %5  低 %6")
                .arg(day.toString(QStringLiteral("yyyy-MM-dd")))
                .arg(span)
                .arg(raw.size())
                .arg(m_plotPoints.size())
                .arg(dayHigh, 0, 'f', 2)
                .arg(dayLow, 0, 'f', 2));
    updateSidePanelValues(m_plotPoints.last().second, 0, false, dayHigh, dayLow,
                          tr("历史分时·本地采样"));
}

void ChartWindow::clearDaySeparators()
{
    for (auto* line : m_daySeparatorLines) {
        if (line) {
            line->hide();
            delete line;
        }
    }
    m_daySeparatorLines.clear();

    for (auto* lbl : m_daySeparatorLabels) {
        if (lbl) {
            lbl->hide();
            delete lbl;
        }
    }
    m_daySeparatorLabels.clear();
    m_dayBoundaryTimestamps.clear();
}

void ChartWindow::updateDaySeparators()
{
    if (!m_chart || !isMultiDayIntradayMode() || m_dayBoundaryTimestamps.isEmpty() || !m_series) {
        for (auto* l : m_daySeparatorLines) if (l) l->hide();
        for (auto* t : m_daySeparatorLabels) if (t) t->hide();
        return;
    }

    const QRectF plotRect = m_chart->plotArea();
    if (plotRect.width() <= 10.0 || plotRect.height() <= 10.0)
        return;

    while (m_daySeparatorLines.size() < m_dayBoundaryTimestamps.size()) {
        auto* line = new QGraphicsLineItem(m_chart);
        line->setZValue(20);
        line->setEnabled(false);
        line->setAcceptedMouseButtons(Qt::NoButton);
        QPen p(QColor(120, 140, 170, 110));
        p.setStyle(Qt::DashLine);
        p.setWidth(1);
        line->setPen(p);
        m_daySeparatorLines.append(line);

        auto* lbl = new QGraphicsSimpleTextItem(m_chart);
        lbl->setZValue(21);
        lbl->setEnabled(false);
        lbl->setAcceptedMouseButtons(Qt::NoButton);
        lbl->setBrush(QBrush(QColor(139, 155, 180, 200)));
        QFont f = lbl->font();
        f.setPixelSize(10);
        lbl->setFont(f);
        m_daySeparatorLabels.append(lbl);
    }

    for (int i = 0; i < m_dayBoundaryTimestamps.size(); ++i) {
        const qint64 ts = m_dayBoundaryTimestamps.at(i);
        const QPointF pt = m_chart->mapToPosition(QPointF(static_cast<qreal>(ts), 0.0), m_series);
        auto* line = m_daySeparatorLines.at(i);
        auto* lbl = m_daySeparatorLabels.at(i);

        if (pt.x() >= plotRect.left() && pt.x() <= plotRect.right()) {
            line->setLine(pt.x(), plotRect.top(), pt.x(), plotRect.bottom());
            line->show();

            const QString dtStr = QDateTime::fromMSecsSinceEpoch(ts).toString(QStringLiteral("MM-dd"));
            lbl->setText(dtStr);
            lbl->setPos(pt.x() + 4, plotRect.top() + 6);
            lbl->show();
        } else {
            line->hide();
            lbl->hide();
        }
    }

    for (int i = m_dayBoundaryTimestamps.size(); i < m_daySeparatorLines.size(); ++i) {
        if (m_daySeparatorLines.at(i)) m_daySeparatorLines.at(i)->hide();
        if (m_daySeparatorLabels.at(i)) m_daySeparatorLabels.at(i)->hide();
    }
}

void ChartWindow::loadMultiDayIntraday(int)
{
    updateIntradayOverlay();
}

void ChartWindow::updateIntradayOverlay()
{
    if (!isIntradayMode()) {
        for (auto* s : {m_yesterdaySeries, m_day2Series, m_day3Series, m_day4Series}) {
            if (s) { s->clear(); s->setVisible(false); }
        }
        m_activeOverlayCurves.clear();
        return;
    }

    const int targetDays = targetOverlayDays();
    const QString primCode = currentTypeCode();
    const QDate today = QDate::currentDate();

    struct RawDayInfo {
        QDate date;
        QVector<QPair<QDateTime, double>> points;
    };
    QVector<RawDayInfo> dayInfos;

    // 1. 获取今日有效分时数据
    auto todayPts = HistoryCache::instance().todayPoints();
    if (todayPts.isEmpty()) {
        todayPts = ExtremeDatabase::instance().loadIntradaySamples(today, primCode);
        if (todayPts.isEmpty() && primCode != QStringLiteral("gj") && primCode != QStringLiteral("xau")) {
            todayPts = ExtremeDatabase::instance().loadIntradaySamples(today, QStringLiteral("zs"));
        }
    }
    if (!todayPts.isEmpty()) {
        dayInfos.append({today, todayPts});
    }

    // 2. 依次向后查找历史交易日样本（最多回溯 20 天以跳过周末/节假日）
    for (int offset = 1; offset <= 20 && dayInfos.size() < targetDays; ++offset) {
        const QDate candDate = today.addDays(-offset);
        auto pts = ExtremeDatabase::instance().loadIntradaySamples(candDate, primCode);
        if (pts.isEmpty() && primCode != QStringLiteral("gj") && primCode != QStringLiteral("xau")) {
            pts = ExtremeDatabase::instance().loadIntradaySamples(candDate, QStringLiteral("zs"));
        }
        if (!pts.isEmpty()) {
            dayInfos.append({candDate, pts});
        }
    }

    if (dayInfos.isEmpty()) {
        m_activeOverlayCurves.clear();
        for (auto* s : {m_yesterdaySeries, m_day2Series, m_day3Series, m_day4Series}) {
            if (s) { s->clear(); s->setVisible(false); }
        }
        return;
    }

    // 确定时间轴对齐基准日期（今日分时模式下始终锚定今日，避免今日暂无样本时误将昨日日期当作基准）
    const QDate baseDate = isTodayIntradayMode() ? today : dayInfos.first().date;
    const bool hasTodaySlot = (!dayInfos.isEmpty() && dayInfos.first().date == today) || !isTodayIntradayMode();
    if (!hasTodaySlot && isTodayIntradayMode()) {
        m_plotPoints.clear();
        if (m_series) {
            m_series->clear();
            m_series->setName(tr("今日"));
        }
    }

    QList<QLineSeries*> seriesSlots = {
        m_series, m_yesterdaySeries, m_day2Series, m_day3Series, m_day4Series
    };

    m_activeOverlayCurves.clear();
    const bool dark = AppSettings::instance().darkTheme();

    const QVector<QColor> darkColors = {
        QColor(110, 168, 254), // 今日：亮蓝
        QColor(82, 196, 170),  // 昨日：青碧
        QColor(180, 140, 240), // 前日：暖紫
        QColor(250, 173, 20),  // 4日前：琥珀金
        QColor(245, 108, 108)  // 5日前：珊瑚红
    };
    const QVector<QColor> lightColors = {
        QColor(0, 82, 217),    // 今日：深蓝
        QColor(16, 142, 115),  // 昨日：青绿
        QColor(122, 59, 180),  // 前日：典雅紫
        QColor(217, 119, 6),   // 4日前：深橙
        QColor(190, 40, 80)    // 5日前：深红莓
    };
    const auto& palette = dark ? darkColors : lightColors;

    for (int i = 0; i < seriesSlots.size(); ++i) {
        auto* s = seriesSlots.at(i);
        if (!s) continue;

        const int infoIdx = hasTodaySlot ? i : (i - 1);
        if (infoIdx < 0 || infoIdx >= dayInfos.size() || i >= targetDays) {
            if (s != m_series) {
                s->clear();
                s->setVisible(false);
            }
            continue;
        }

        const auto& dInfo = dayInfos.at(infoIdx);
        const auto& raw = dInfo.points;
        if (raw.isEmpty()) {
            if (s != m_series) {
                s->clear();
                s->setVisible(false);
            }
            continue;
        }

        // 计算该日高低点
        int rawHi = 0, rawLo = 0;
        for (int k = 1; k < raw.size(); ++k) {
            if (raw.at(k).second > raw.at(rawHi).second) rawHi = k;
            if (raw.at(k).second < raw.at(rawLo).second) rawLo = k;
        }
        const double dHigh = raw.at(rawHi).second;
        const double dLow = raw.at(rawLo).second;
        const double lastPx = raw.last().second;

        // 抽稀至 ~300 点
        QVector<QPair<QDateTime, double>> sampled;
        sampled.reserve(qMin(raw.size(), 400));
        QString lastMinute;
        for (int k = 0; k < raw.size(); ++k) {
            const auto& pt = raw.at(k);
            const QString mk = pt.first.toString(QStringLiteral("HH:mm"));
            const bool force = (k == 0 || k == raw.size() - 1 || k == rawHi || k == rawLo);
            if (force || mk != lastMinute) {
                sampled.append(pt);
                lastMinute = mk;
            } else {
                sampled.last() = pt;
            }
        }

        QVector<QPair<QDateTime, double>> filtered;
        if (sampled.size() <= 300) {
            filtered = sampled;
        } else {
            const int step = sampled.size() / 300 + 1;
            for (int k = 0; k < sampled.size(); k += step)
                filtered.append(sampled.at(k));
            if (filtered.isEmpty() || filtered.last().first != sampled.last().first)
                filtered.append(sampled.last());

            auto hasNear = [&](const QDateTime& ts, double price) {
                for (const auto& p : filtered) {
                    if (p.first == ts || (qAbs(p.second - price) < 1e-6 && qAbs(p.first.secsTo(ts)) < 120))
                        return true;
                }
                return false;
            };
            if (!hasNear(raw.at(rawHi).first, dHigh))
                filtered.append(raw.at(rawHi));
            if (!hasNear(raw.at(rawLo).first, dLow))
                filtered.append(raw.at(rawLo));
            std::sort(filtered.begin(), filtered.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
        }

        // 将分时时刻映射到 baseDate 同一天上（同刻重叠对比形态）
        QVector<QPair<QDateTime, double>> mappedPts;
        mappedPts.reserve(filtered.size());
        for (const auto& p : filtered) {
            const QDateTime mapped(baseDate, p.first.time());
            mappedPts.append({mapped, p.second});
        }

        if (s == m_series) {
            m_plotPoints = mappedPts;
            m_series->clear();
            for (const auto& mp : mappedPts) {
                m_series->append(mp.first.toMSecsSinceEpoch(), mp.second);
            }
            m_series->setVisible(true);
        } else {
            s->clear();
            for (const auto& mp : mappedPts) {
                s->append(mp.first.toMSecsSinceEpoch(), mp.second);
            }
            s->setVisible(true);
        }

        QString nameTag;
        if (i == 0) {
            nameTag = (dInfo.date == today) ? tr("今日") : tr("最新 (%1)").arg(dInfo.date.toString(QStringLiteral("MM-dd")));
        } else if (i == 1) {
            nameTag = tr("昨日 (%1)").arg(dInfo.date.toString(QStringLiteral("MM-dd")));
        } else if (i == 2) {
            nameTag = tr("前日 (%1)").arg(dInfo.date.toString(QStringLiteral("MM-dd")));
        } else {
            nameTag = tr("%1日前 (%2)").arg(i + 1).arg(dInfo.date.toString(QStringLiteral("MM-dd")));
        }
        s->setName(nameTag);

        DayOverlayCurve curveData;
        curveData.date = dInfo.date;
        curveData.name = nameTag;
        curveData.color = palette.value(i, Qt::white);
        curveData.high = dHigh;
        curveData.low = dLow;
        curveData.lastPrice = lastPx;
        curveData.mappedPoints = mappedPts;
        curveData.series = s;
        m_activeOverlayCurves.append(curveData);
    }

    applyChartTheme();

    if (m_axisX && !m_activeOverlayCurves.isEmpty()) {
        m_axisX->setFormat(QStringLiteral("HH:mm"));
        if (!m_userZoomedX) {
            applyIntradaySpanRange();
        }
    }

    autoFitYForVisibleRange();

    if (m_chart && !m_activeOverlayCurves.isEmpty()) {
        const auto& c0 = m_activeOverlayCurves.first();
        if (targetDays == 2) {
            m_chart->setTitle(
                tr("今日分时走势（含昨日形态同刻对比）  最高 %1  最低 %2  现价 %3")
                    .arg(c0.high, 0, 'f', 2)
                    .arg(c0.low, 0, 'f', 2)
                    .arg(c0.lastPrice, 0, 'f', 2));
            updateSidePanelValues(c0.lastPrice, m_lastPredictPrice, m_hasPredict,
                                  c0.high, c0.low, tr("今/昨同刻对比"));
        } else {
            m_chart->setTitle(
                tr("近 %1 日分时形态同刻对比（已对齐 %2 个交易日）  最高 %3  最低 %4  现价 %5")
                    .arg(targetDays)
                    .arg(m_activeOverlayCurves.size())
                    .arg(c0.high, 0, 'f', 2)
                    .arg(c0.low, 0, 'f', 2)
                    .arg(c0.lastPrice, 0, 'f', 2));
            updateSidePanelValues(c0.lastPrice, 0, false,
                                  c0.high, c0.low, tr("近%1日形态对比").arg(targetDays));
        }
    }
}

void ChartWindow::loadDailyRange(const QDate& from, const QDate& to)
{
    if (!m_series)
        return;
    setWindowTitle(tr("%1 ~ %2 日线")
                       .arg(from.toString(QStringLiteral("yyyy-MM-dd")))
                       .arg(to.toString(QStringLiteral("yyyy-MM-dd"))));

    m_series->clear();
    if (m_forecastSeries) m_forecastSeries->clear();
    if (m_forecastLowSeries) m_forecastLowSeries->clear();
    if (m_fib50Series) { m_fib50Series->clear(); m_fib50Series->setVisible(false); }
    if (m_fib618Series) { m_fib618Series->clear(); m_fib618Series->setVisible(false); }
    if (m_currentSeries) m_currentSeries->clear();
    if (m_highSeries) m_highSeries->clear();
    if (m_lowSeries) m_lowSeries->clear();
    hideCrosshair();
    m_hasPredict = false;

    const QString primCode = currentTypeCode();
    const QString secCode = (primCode == QStringLiteral("gj") || primCode == QStringLiteral("xau"))
                                ? QStringLiteral("zs")
                                : QStringLiteral("gj");
    m_secondaryPlotPoints = ExtremeDatabase::instance().loadDailyClosesRange(from, to, secCode);
    if (!m_secondaryPlotPoints.isEmpty()) {
        std::sort(m_secondaryPlotPoints.begin(), m_secondaryPlotPoints.end(),
                  [](const auto &a, const auto &b) { return a.first < b.first; });
        m_lastCounterpartPrice = m_secondaryPlotPoints.last().second;
    } else {
        m_secondaryPlotPoints.clear();
    }

    m_plotPoints = ExtremeDatabase::instance().loadDailyClosesRange(
        from, to, currentTypeCode());
    if (m_plotPoints.isEmpty())
        m_plotPoints = ExtremeDatabase::instance().loadDailyClosesRange(
            from, to, QStringLiteral("gj"));

    if (m_plotPoints.isEmpty()) {
        if (m_chart)
            m_chart->setTitle(tr("%1 ~ %2 · 无本地日线（请运行历史导入脚本或保持程序累积）")
                                  .arg(from.toString(QStringLiteral("yyyy-MM-dd")))
                                  .arg(to.toString(QStringLiteral("yyyy-MM-dd"))));
        if (m_axisX)
            m_axisX->setRange(QDateTime(from, QTime(0, 0)), QDateTime(to, QTime(23, 59)));
        updateSidePanelValues(0, 0, false, 0, 0, tr("无数据"));
        return;
    }

    double minP = m_plotPoints.first().second, maxP = minP;
    int hi = 0, lo = 0;
    for (int i = 0; i < m_plotPoints.size(); ++i) {
        m_series->append(m_plotPoints.at(i).first.toMSecsSinceEpoch(),
                         m_plotPoints.at(i).second);
        if (m_plotPoints.at(i).second > maxP) {
            maxP = m_plotPoints.at(i).second;
            hi = i;
        }
        if (m_plotPoints.at(i).second < minP) {
            minP = m_plotPoints.at(i).second;
            lo = i;
        }
    }
    if (m_highSeries) {
        m_highSeries->append(m_plotPoints.at(hi).first.toMSecsSinceEpoch(), maxP);
        m_highSeries->setVisible(true);
    }
    if (m_lowSeries) {
        m_lowSeries->append(m_plotPoints.at(lo).first.toMSecsSinceEpoch(), minP);
        m_lowSeries->setVisible(true);
    }
    if (m_axisX) {
        const QDateTime x0 = QDateTime(from, QTime(0, 0)).addDays(-1);
        const QDateTime x1 = QDateTime(to, QTime(23, 59)).addDays(1);
        m_axisX->setRange(x0, x1);
        m_defaultMinX = x0;
        m_defaultMaxX = x1;
    }
    const double margin = qMax(0.5, (maxP - minP) * 0.12);
    if (m_axisY)
        m_axisY->setRange(minP - margin, maxP + margin);
    if (m_chart)
        m_chart->setTitle(tr("%1 ~ %2 日线（%3天）  高 %4  低 %5")
                              .arg(from.toString(QStringLiteral("yyyy-MM-dd")))
                              .arg(to.toString(QStringLiteral("yyyy-MM-dd")))
                              .arg(m_plotPoints.size())
                              .arg(maxP, 0, 'f', 2)
                              .arg(minP, 0, 'f', 2));
    updateSidePanelValues(m_plotPoints.last().second, 0, false, maxP, minP, tr("日线区间"));
}

void ChartWindow::updateMonthSeries()
{
    // 兼容旧调用：按当前日期控件查询
    applyPeriodSelection();
}

void ChartWindow::onExportCsv()
{
    if (m_plotPoints.isEmpty()) {
        QMessageBox::information(this, tr("导出"), tr("当前没有可导出的数据点。"));
        return;
    }
    const QString suggest = isMultiDayIntradayMode()
        ? QStringLiteral("intraday-recent%1d-%2.csv").arg(multiDayCount()).arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")))
        : (isIntradayMode()
            ? QStringLiteral("intraday-%1.csv").arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")))
            : QStringLiteral("month-%1.csv").arg(m_periodCombo ? m_periodCombo->currentData().toInt() : 0));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出 CSV"), suggest, tr("CSV 文件 (*.csv)"));
    if (path.isEmpty())
        return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, tr("导出"), tr("无法写入文件：%1").arg(path));
        return;
    }
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    ts << "time,price\n";
    for (const auto& p : m_plotPoints) {
        ts << p.first.toString(Qt::ISODateWithMs) << ","
           << QString::number(p.second, 'f', 4) << "\n";
    }
    f.close();
    QMessageBox::information(this, tr("导出"), tr("已导出 %1 个点。").arg(m_plotPoints.size()));
}

void ChartWindow::applyChartTheme()
{
    const bool dark = AppSettings::instance().darkTheme();
    if (!m_chart)
        return;

    // 曲线笔触：深色底用高对比色，避免「发白虚线」与看不清
    auto setDash = [](QLineSeries* s, const QColor& c, int width = 2) {
        if (!s) return;
        QPen pen(c);
        pen.setStyle(Qt::DashLine);
        pen.setWidth(width);
        s->setPen(pen);
    };
    auto setSolid = [](QLineSeries* s, const QColor& c, int width = 2) {
        if (!s) return;
        QPen pen(c);
        pen.setStyle(Qt::SolidLine);
        pen.setWidth(width);
        s->setPen(pen);
    };
    auto setDot = [](QLineSeries* s, const QColor& c, int width = 1) {
        if (!s) return;
        QPen pen(c);
        pen.setStyle(Qt::DotLine);
        pen.setWidth(width);
        s->setPen(pen);
    };

    if (dark) {
        m_chart->setBackgroundBrush(QBrush(QColor(15, 18, 28)));
        m_chart->setPlotAreaBackgroundBrush(QBrush(QColor(22, 27, 40)));
        m_chart->setTitleBrush(QBrush(QColor(232, 234, 237)));
        if (m_axisX) {
            m_axisX->setLabelsColor(QColor(139, 147, 167));
            m_axisX->setGridLineColor(QColor(42, 51, 71));
            m_axisX->setTitleBrush(QBrush(QColor(139, 147, 167)));
        }
        if (m_axisY) {
            m_axisY->setLabelsColor(QColor(139, 147, 167));
            m_axisY->setGridLineColor(QColor(42, 51, 71));
            m_axisY->setTitleBrush(QBrush(QColor(139, 147, 167)));
        }
        if (m_sidePanel)
            m_sidePanel->setStyleSheet(
                "QFrame{background:#161b27;border:1px solid #2a3347;border-radius:14px;}"
                "QLabel{color:#8b93a7;}");
        setStyleSheet("background:#1a1d23;");

        setSolid(m_series, QColor(110, 168, 254), 2);           // 实际：亮蓝
        setSolid(m_ma5Series, QColor(61, 214, 140), 2);
        setSolid(m_ma10Series, QColor(255, 193, 7), 2);
        setSolid(m_ma20Series, QColor(167, 139, 250), 2);
        setDot(m_yesterdaySeries, QColor(82, 196, 170), 2);     // 昨日：青碧
        setSolid(m_day2Series, QColor(180, 140, 240), 2);       // 前日：暖紫
        setSolid(m_day3Series, QColor(250, 173, 20), 2);        // 4日前：琥珀金
        setSolid(m_day4Series, QColor(245, 108, 108), 2);       // 5日前：珊瑚红
        setDash(m_forecastSeries, QColor(255, 82, 82), 2);      // 预测高：鲜红虚线
        setDash(m_forecastLowSeries, QColor(0, 230, 118), 2);   // 预测低：鲜绿虚线
        setDash(m_fib50Series, QColor(250, 173, 20), 2);        // Fib 50%: 暖金虚线
        setDash(m_fib618Series, QColor(82, 196, 26), 2);        // Fib 61.8%: 翠绿虚线

        if (m_currentSeries) {
            m_currentSeries->setMarkerShape(QScatterSeries::MarkerShapeCircle);
            m_currentSeries->setColor(QColor(255, 77, 79));
            m_currentSeries->setBorderColor(QColor(255, 255, 255));
        }
    } else {
        m_chart->setBackgroundBrush(QBrush(QColor(255, 255, 255)));
        m_chart->setPlotAreaBackgroundBrush(QBrush(QColor(248, 249, 250)));
        m_chart->setTitleBrush(QBrush(QColor(33, 37, 41)));
        if (m_axisX) {
            m_axisX->setLabelsColor(QColor(80, 80, 80));
            m_axisX->setGridLineColor(QColor(230, 230, 230));
            m_axisX->setTitleBrush(QBrush(QColor(80, 80, 80)));
        }
        if (m_axisY) {
            m_axisY->setLabelsColor(QColor(80, 80, 80));
            m_axisY->setGridLineColor(QColor(230, 230, 230));
            m_axisY->setTitleBrush(QBrush(QColor(80, 80, 80)));
        }
        setStyleSheet("background:#f5f6f8;");

        setSolid(m_series, QColor(0, 82, 217), 2);
        setSolid(m_ma5Series, QColor(230, 126, 34), 2);
        setSolid(m_ma10Series, QColor(241, 196, 15), 2);
        setSolid(m_ma20Series, QColor(155, 89, 182), 2);
        setDot(m_yesterdaySeries, QColor(16, 142, 115), 2);     // 昨日：青绿
        setSolid(m_day2Series, QColor(122, 59, 180), 2);        // 前日：典雅紫
        setSolid(m_day3Series, QColor(217, 119, 6), 2);         // 4日前：深橙
        setSolid(m_day4Series, QColor(190, 40, 80), 2);         // 5日前：深红莓
        setDash(m_forecastSeries, QColor(231, 76, 60), 2);      // 预测高：红虚线
        setDash(m_forecastLowSeries, QColor(39, 174, 96), 2);   // 预测低：绿虚线
        setDash(m_fib50Series, QColor(212, 107, 8), 2);         // Fib 50%: 琥珀金虚线
        setDash(m_fib618Series, QColor(56, 158, 13), 2);        // Fib 61.8%: 墨绿虚线

        if (m_currentSeries) {
            m_currentSeries->setMarkerShape(QScatterSeries::MarkerShapeCircle);
            m_currentSeries->setColor(QColor(255, 77, 79));
            m_currentSeries->setBorderColor(QColor(255, 255, 255));
        }
        // 侧栏始终深色卡片风格，避免浅色主题把数字刷成深色导致看不清
        applySidePanelChrome();
    }

    const QVector<QColor> darkColors = {
        QColor(110, 168, 254), QColor(82, 196, 170), QColor(180, 140, 240),
        QColor(250, 173, 20), QColor(245, 108, 108)
    };
    const QVector<QColor> lightColors = {
        QColor(0, 82, 217), QColor(16, 142, 115), QColor(122, 59, 180),
        QColor(217, 119, 6), QColor(190, 40, 80)
    };
    const auto& curPal = dark ? darkColors : lightColors;
    for (int i = 0; i < m_activeOverlayCurves.size(); ++i) {
        if (i < curPal.size())
            m_activeOverlayCurves[i].color = curPal[i];
    }

    for (auto* l : m_daySeparatorLines) {
        if (l) {
            QPen p(dark ? QColor(120, 140, 170, 110) : QColor(160, 175, 195, 140));
            p.setStyle(Qt::DashLine);
            p.setWidth(1);
            l->setPen(p);
        }
    }
    for (auto* lbl : m_daySeparatorLabels) {
        if (lbl) {
            lbl->setBrush(QBrush(dark ? QColor(139, 155, 180, 200) : QColor(100, 110, 125, 220)));
        }
    }

    // 十字准星样式
    const QColor crossColor = dark ? QColor(140, 175, 230, 160) : QColor(80, 110, 160, 160);
    QPen crossPen(crossColor);
    crossPen.setStyle(Qt::DashLine);
    crossPen.setWidth(1);
    if (m_crosshairVLine) m_crosshairVLine->setPen(crossPen);
    if (m_crosshairHLine) m_crosshairHLine->setPen(crossPen);

    if (m_crosshairDot) {
        m_crosshairDot->setPen(QPen(QColor(255, 255, 255, 230), 1.5));
        m_crosshairDot->setBrush(QBrush(dark ? QColor(110, 168, 254) : QColor(0, 82, 217)));
    }

    if (m_chart->legend()) {
        m_chart->legend()->setLabelColor(dark ? QColor(220, 220, 220) : QColor(60, 60, 60));
        m_chart->legend()->setBackgroundVisible(false);
    }
    applySidePanelChrome();
}


void ChartWindow::applySidePanelChrome()
{
    auto valStyle = [](const QString& color, int size = 13) {
        return QStringLiteral(
                   "color:%1;font-size:%2px;font-weight:600;"
                   "font-family:Consolas,'Microsoft YaHei UI',monospace;")
            .arg(color).arg(size);
    };
    if (m_sideClockLabel)
        m_sideClockLabel->setStyleSheet(
            "color:#5b8def;font-size:13px;font-weight:600;font-family:Consolas,monospace;");
    if (m_sideSessionLabel)
        m_sideSessionLabel->setStyleSheet(
            "color:#a8b3c7;font-size:11px;padding:2px 8px;background:#1c2433;border-radius:8px;");
    if (m_sideCurrentLabel)
        m_sideCurrentLabel->setStyleSheet(
            "color:#ffffff;font-size:16px;font-weight:700;font-family:Consolas,monospace;");
    if (m_sideHighLabel)
        m_sideHighLabel->setStyleSheet(valStyle("#f07178", 13));
    if (m_sideLowLabel)
        m_sideLowLabel->setStyleSheet(valStyle("#7fd99a", 13));
    if (m_sideForecastCard)
        m_sideForecastCard->setStyleSheet(
            "QFrame#forecastCard{background:#151a26;border:1px solid #28374d;border-radius:8px;}");
    if (m_sidePredictHighLabel)
        m_sidePredictHighLabel->setStyleSheet(valStyle("#ff8b7a", 13));
    if (m_sidePredictLowLabel)
        m_sidePredictLowLabel->setStyleSheet(valStyle("#6bcb8a", 13));
    if (m_sideModeLabel)
        m_sideModeLabel->setStyleSheet(
            "color:#8b9bb4;font-size:10px;padding:1px 6px;"
            "background:#1e2638;border-radius:4px;border:1px solid #2f3d54;");
    if (m_sidePredictHighTimeLabel)
        m_sidePredictHighTimeLabel->setStyleSheet(
            "color:#ffa08a;font-size:11px;font-weight:600;font-family:'Segoe UI','Microsoft YaHei UI',sans-serif;");
    if (m_sidePredictLowTimeLabel)
        m_sidePredictLowTimeLabel->setStyleSheet(
            "color:#80e0a0;font-size:11px;font-weight:600;font-family:'Segoe UI','Microsoft YaHei UI',sans-serif;");
    if (m_sideCatalystLabel)
        m_sideCatalystLabel->setStyleSheet(
            "QLabel#catalystLabel{color:#ffe58f;font-size:11px;line-height:1.3;"
            "background:#1a2233;border:1px solid #2f3d54;border-radius:4px;padding:4px 6px;}");
    if (m_sidePanel)
        m_sidePanel->setStyleSheet(
            "QFrame#sidePanel{background:#12161f;border:1px solid #2a3347;border-radius:12px;}"
            "QLabel{background:transparent;}");
    if (m_sideForecastList)
        m_sideForecastList->setStyleSheet(
            "QListWidget#forecastList{"
            "  background:#0e1219;border:1px solid #2a3347;border-radius:8px;"
            "  color:#c5cddb;font-size:11px;outline:none;}"
            "QListWidget#forecastList::item{padding:5px 6px;border-bottom:1px solid #1a2233;}"
            "QListWidget#forecastList::item:hover{background:#141c2b;}"
            "QListWidget#forecastList::item:selected{background:#1c2a40;color:#e8eaed;}");
}

void ChartWindow::onMaOptionChanged()
{
    updateMovingAverages();
    if (m_chartView)
        m_chartView->viewport()->update();
}

void ChartWindow::updateMovingAverages()
{
    if (!m_ma5Series || !m_ma20Series)
        return;

    m_ma5Series->clear();
    if (m_ma10Series)
        m_ma10Series->clear();
    m_ma20Series->clear();

    const bool want5 = m_ma5Action && m_ma5Action->isChecked();
    const bool want10 = m_ma10Action && m_ma10Action->isChecked();
    const bool want20 = m_ma20Action && m_ma20Action->isChecked();
    const bool any = want5 || want10 || want20;
    const bool intraday = isIntradayMode();

    m_ma5Series->setVisible(want5 && intraday);
    if (m_ma10Series)
        m_ma10Series->setVisible(want10 && intraday);
    m_ma20Series->setVisible(want20 && intraday);

    // 勾选均线时绝不能关掉预测线
    m_ma5Series->setVisible(want5);
    if (m_ma10Series)
        m_ma10Series->setVisible(want10);
    m_ma20Series->setVisible(want20);

    // 勾选均线时绝不能关掉预测线
    if (intraday)
        setForecastVisible(true);

    if (!any || m_plotPoints.isEmpty()) {
        if (m_chart)
            m_chart->update();
        return;
    }

    const int n = m_plotPoints.size();
    double pxMin = m_plotPoints.first().second, pxMax = pxMin;

    if (!intraday) {
        // ==================== 日线模式：基于多日历史收盘计算日线 MA5 / MA10 / MA20 ====================
        const QDate firstDate = m_plotPoints.first().first.date();
        auto preCloses = ExtremeDatabase::instance().loadDailyClosesRange(
            firstDate.addDays(-45), firstDate.addDays(-1), currentTypeCode());
        if (preCloses.size() < 20) {
            auto gjPre = ExtremeDatabase::instance().loadDailyClosesRange(
                firstDate.addDays(-45), firstDate.addDays(-1), QStringLiteral("gj"));
            if (!gjPre.isEmpty() && !m_plotPoints.isEmpty()) {
                const double r = m_plotPoints.first().second / gjPre.last().second;
                for (auto& pc : gjPre)
                    pc.second *= r;
                preCloses = gjPre;
            }
        }

        QVector<QPair<QDateTime, double>> allCloses = preCloses;
        allCloses.append(m_plotPoints);

        const int total = allCloses.size();
        const int offset = preCloses.size();

        auto calcDailyMa = [&](int win, QLineSeries* series) {
            if (!series) return;
            series->setName(QStringLiteral("MA%1").arg(win));
            for (int i = offset; i < total; ++i) {
                if (i + 1 < win) continue;
                double sum = 0.0;
                for (int k = i - win + 1; k <= i; ++k)
                    sum += allCloses.at(k).second;
                const double ma = sum / static_cast<double>(win);
                series->append(allCloses.at(i).first.toMSecsSinceEpoch(), ma);
                pxMin = qMin(pxMin, ma);
                pxMax = qMax(pxMax, ma);
            }
        };

        if (want5) calcDailyMa(5, m_ma5Series);
        if (want10 && m_ma10Series) calcDailyMa(10, m_ma10Series);
        if (want20) calcDailyMa(20, m_ma20Series);

    } else {
        // ==================== 分时模式：绘制贴合分时行情的灵动平滑均线曲线 ====================
        const double lastPx = m_plotPoints.last().second;
        // 获取多日历史日线收盘价，优先当前品种（如浙商），不足20天自动使用伦敦金(gj)折算补齐
        auto closes = ExtremeDatabase::instance().loadRecentDailyCloses(30, currentTypeCode());
        if (closes.size() < 20) {
            auto gjCloses = ExtremeDatabase::instance().loadRecentDailyCloses(30, QStringLiteral("gj"));
            if (!gjCloses.isEmpty() && lastPx > 0.0) {
                const double lastGj = gjCloses.last().second;
                const double ratio = (lastGj > 0.0) ? (lastPx / lastGj) : 1.0;
                for (auto& c : gjCloses)
                    c.second *= ratio;
                closes = gjCloses;
            }
        }

        auto getSumPrev = [&](int days) -> double {
            if (closes.size() < days) return 0.0;
            double s = 0.0;
            for (int i = closes.size() - days; i < closes.size(); ++i)
                s += closes.at(i).second;
            return s;
        };
        const double sum4 = getSumPrev(4);
        const double sum9 = getSumPrev(9);
        const double sum19 = getSumPrev(19);

        // 分时价格前缀和
        QVector<double> pref(n + 1, 0.0);
        for (int i = 0; i < n; ++i)
            pref[i + 1] = pref[i] + m_plotPoints.at(i).second;

        auto rollingAvg = [&](int i, int win) -> double {
            const int w = qMin(i + 1, win);
            return (pref[i + 1] - pref[i + 1 - w]) / static_cast<double>(w);
        };

        const int step = qMax(1, n / 350);

        auto fillIntradayCurve = [&](QLineSeries* series, int maDays, double sumPrev, int rollingWin) {
            if (!series) return;
            series->setName(QStringLiteral("MA%1").arg(maDays));
            const bool hasHist = (sumPrev > 0.0);

            for (int i = 0; i < n; i += step) {
                const double rAvg = rollingAvg(i, rollingWin);
                const double maVal = hasHist ? ((sumPrev + rAvg) / static_cast<double>(maDays)) : rAvg;
                if (maVal > 0.0) {
                    series->append(m_plotPoints.at(i).first.toMSecsSinceEpoch(), maVal);
                    pxMin = qMin(pxMin, maVal);
                    pxMax = qMax(pxMax, maVal);
                }
            }
            const double rLast = rollingAvg(n - 1, rollingWin);
            const double maLast = hasHist ? ((sumPrev + rLast) / static_cast<double>(maDays)) : rLast;
            if (maLast > 0.0) {
                series->append(m_plotPoints.last().first.toMSecsSinceEpoch(), maLast);
                pxMin = qMin(pxMin, maLast);
                pxMax = qMax(pxMax, maLast);
            }
        };

        // 产生真实起伏的均线曲线
        if (want5) fillIntradayCurve(m_ma5Series, 5, sum4, 8);
        if (want10 && m_ma10Series) fillIntradayCurve(m_ma10Series, 10, sum9, 16);
        if (want20) fillIntradayCurve(m_ma20Series, 20, sum19, 30);
    }

    // Y 轴自适应均线范围
    if (m_axisY && pxMax > pxMin && intraday) {
        const double pad = qMax(0.3, (pxMax - pxMin) * 0.08);
        const double curMin = m_axisY->min();
        const double curMax = m_axisY->max();
        const double yLo = qMin(curMin, pxMin - pad);
        const double yHi = qMax(curMax, pxMax + pad);
        m_axisY->setRange(yLo, yHi);
    }

    // 确保轴正确绑定
    if (m_axisX && m_axisY) {
        for (QLineSeries* s : {m_ma5Series, m_ma10Series, m_ma20Series,
                               m_forecastSeries, m_forecastLowSeries,
                               m_fib50Series, m_fib618Series}) {
            if (!s) continue;
            const auto axes = s->attachedAxes();
            if (!axes.contains(m_axisX))
                s->attachAxis(m_axisX);
            if (!axes.contains(m_axisY))
                s->attachAxis(m_axisY);
        }
    }

    if (m_chart)
        m_chart->update();
    if (m_chartView)
        m_chartView->viewport()->update();
}

void ChartWindow::updateYesterdayOverlay()
{
    updateIntradayOverlay();
}


QString ChartWindow::buildAdviceText(double price) const
{
    QStringList tips;
    const QString src = currentTypeCode();

    if (!TradingSession::isTradingNow(src)) {
        tips << tr("非交易时段");
        tips << TradingSession::hoursDescription(src);
        return tips.join(QStringLiteral(" · "));
    }

    // 1) 趋势：现价 vs 分时均价
    QString trend = tr("震荡");
    QString reason;
    if (m_plotPoints.size() >= 8 && price > 0.0) {
        double sum = 0.0;
        for (const auto& p : m_plotPoints)
            sum += p.second;
        const double vwap = sum / m_plotPoints.size();
        const double n = m_plotPoints.size();
        const int take = qMin(12, (int)n);
        double recent = 0.0;
        for (int i = (int)n - take; i < (int)n; ++i)
            recent += m_plotPoints.at(i).second;
        recent /= take;
        const double band = qMax(0.15, vwap * 0.0008);
        if (price > vwap + band && recent >= vwap)
            trend = tr("偏强");
        else if (price < vwap - band && recent <= vwap)
            trend = tr("偏弱");
        reason = tr("均价%1").arg(vwap, 0, 'f', 2);
    }
    tips << tr("趋势%1").arg(trend);
    if (!reason.isEmpty())
        tips << reason;

    // 2) 计划价
    const auto& st = AppSettings::instance();
    if (st.planEnabled() && price > 0.0) {
        if (st.planInvalidPrice() > 0.0) {
            const double inv = st.planInvalidPrice();
            if (qAbs(price - inv) / qMax(price, inv) < 0.0015 || price <= inv * 0.999)
                tips << tr("触及失效价%1").arg(inv, 0, 'f', 2);
        }
        if (st.planBuyPrice() > 0.0 && price <= st.planBuyPrice() * 1.001)
            tips << tr("靠近买入观察%1").arg(st.planBuyPrice(), 0, 'f', 2);
        if (st.planSellPrice() > 0.0 && price >= st.planSellPrice() * 0.999)
            tips << tr("靠近卖出观察%1").arg(st.planSellPrice(), 0, 'f', 2);
    }

    // 3) 命中率
    const auto& ft = ForecastTracker::instance();
    if (ft.totalEvaluated() >= 4)
        tips << tr("预测命中%1%").arg(ft.hitRatePercent(), 0, 'f', 0);

    if (EventCalendar::isHighImpactDay())
        tips << tr("今日宏观高波动");

    return tips.join(QStringLiteral(" · "));
}

void ChartWindow::updateClockAndAdvice()
{
    if (!isVisible())
        return;

    const QDateTime now = QDateTime::currentDateTime();
    if (m_sideClockLabel)
        m_sideClockLabel->setText(now.toString(QStringLiteral("HH:mm:ss")));

    const QString src = currentTypeCode();
    const bool open = TradingSession::isTradingNow(src, now);
    if (m_sideSessionLabel) {
        const QString st = TradingSession::statusText(src, now);
        m_sideSessionLabel->setText(st);
        const int sessState = open ? 1 : 0;
        if (m_lastSessionStyleState != sessState) {
            m_lastSessionStyleState = sessState;
            m_sideSessionLabel->setStyleSheet(
                open ? QStringLiteral(
                           "color:#7fd99a;font-size:11px;padding:2px 6px;"
                           "background:#14301f;border-radius:8px;")
                     : QStringLiteral(
                           "color:#a8b3c7;font-size:11px;padding:2px 6px;"
                           "background:#1c2433;border-radius:8px;"));
        }
        m_sideSessionLabel->setToolTip(TradingSession::hoursDescription(src));
    }

    double price = 0.0;
    if (!m_plotPoints.isEmpty())
        price = m_plotPoints.last().second;

    // 趋势徽章（TWAP 时间加权均价 + 二维卡尔曼即时速度滤波）
    if (m_sideTrendLabel) {
        QString trend = tr("—");
        QString color = QStringLiteral("#e8eaed");
        if (m_plotPoints.size() >= 8 && price > 0.0) {
            double wSum = 0.0;
            double wTotal = 0.0;
            std::vector<goldsdk::IntradayPoint> kpts;
            kpts.reserve(static_cast<size_t>(m_plotPoints.size()));
            for (int i = 0; i < m_plotPoints.size(); ++i) {
                const auto& p = m_plotPoints.at(i);
                const qint64 ms = p.first.toMSecsSinceEpoch();
                kpts.push_back({ms, p.second});
                double dtSec = 10.0;
                if (i + 1 < m_plotPoints.size()) {
                    dtSec = qBound(1.0, (m_plotPoints.at(i + 1).first.toMSecsSinceEpoch() - ms) / 1000.0, 300.0);
                }
                wSum += p.second * dtSec;
                wTotal += dtSec;
            }
            const double twap = (wTotal > 0.0) ? (wSum / wTotal) : price;
            const double atr = ExtremeDatabase::instance().computeAtr(10, src);
            const auto kf = goldsdk::ForecastEngine::kalmanTrend(kpts, atr);
            const double band = qMax(0.15, twap * 0.0008);
            const double velZ = kf.valid ? kf.velocityZ : 0.0;
            const double filtPx = kf.valid ? kf.filteredPrice : price;
            if ((kf.valid && velZ >= 0.45 && filtPx >= twap - band * 0.25) ||
                (price > twap + band && velZ >= 0.0)) {
                trend = tr("偏强");
                color = QStringLiteral("#7fd99a");
            } else if ((kf.valid && velZ <= -0.45 && filtPx <= twap + band * 0.25) ||
                       (price < twap - band && velZ <= 0.0)) {
                trend = tr("偏弱");
                color = QStringLiteral("#f07178");
            } else {
                trend = tr("震荡");
                color = QStringLiteral("#e8c547");
            }
            m_sideTrendLabel->setToolTip(
                tr("现价 %1 · TWAP均价 %2 · 卡尔曼平滑 %3 (速度Z %4)")
                    .arg(price, 0, 'f', 2)
                    .arg(twap, 0, 'f', 2)
                    .arg(filtPx, 0, 'f', 2)
                    .arg(velZ, 0, 'f', 2));
        }
        m_sideTrendLabel->setText(trend);
        if (m_lastTrendStyleColor != color) {
            m_lastTrendStyleColor = color;
            m_sideTrendLabel->setStyleSheet(
                QStringLiteral("color:%1;font-size:13px;font-weight:600;").arg(color));
        }
    }

    if (m_sideHitRateLabel) {
        const auto& ft = ForecastTracker::instance();
        if (ft.totalEvaluated() > 0) {
            m_sideHitRateLabel->setText(
                tr("%1% (%2组)")
                    .arg(ft.hitRatePercent(), 0, 'f', 0)
                    .arg(ft.totalEvaluated() / 2));
            m_sideHitRateLabel->setToolTip(
                tr("来自已结算预测日志（非日线导入）\n"
                   "高命中 %1% / 低命中 %2% / 待结算 %3\n"
                   "区间覆盖率(PICP) %4% · Winkler评分 %5 · MAE %6")
                    .arg(ft.highHitRatePercent(), 0, 'f', 0)
                    .arg(ft.lowHitRatePercent(), 0, 'f', 0)
                    .arg(ft.pendingCount())
                    .arg(ft.coverageRatePercent(), 0, 'f', 0)
                    .arg(ft.meanWinklerScore(), 0, 'f', 2)
                    .arg(ft.meanAbsError(), 0, 'f', 2));
        } else if (ft.pendingCount() > 0) {
            m_sideHitRateLabel->setText(tr("待结算%1").arg(ft.pendingCount()));
            m_sideHitRateLabel->setToolTip(
                tr("已有预测登记，到期后用今高/今低结算才会计入命中率。"
                   "历史日线脚本不会产生预测命中样本。"));
        } else {
            m_sideHitRateLabel->setText(tr("暂无预测"));
            m_sideHitRateLabel->setToolTip(
                tr("命中率统计的是「预测高/低 vs 实际今高/低」。"
                   "import_historical_gold.py 只导入日线，不生成预测样本。"
                   "开启大模型或本地预测并运行一段时间后才会有命中数据。"));
        }
    }

    if (m_sideAdviceLabel)
        m_sideAdviceLabel->setText(buildAdviceText(price));
}


