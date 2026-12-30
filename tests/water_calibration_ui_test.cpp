#include "first_frame_layout.h"
#include "test_settings_sandbox.h"
#include "plot_axis_checks.h"
#include "IndependentCalibrationFixture.h"
#include <limits>
#include "shared/WaterCalibrationUnits.h"
#include "ground/calibration/WaterCalibrationPage.h"
#include "ground/main/MainWindow.h"
#include "ground/calibration/CalibrationReviewPlot.h"
#include "ground/widgets/VisualTextLabel.h"
#include "shared/theme/AppTheme.h"
#include "shared/session/HarmonicWaveform.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QTimer>
#include <QFrame>
#include <QVariantAnimation>
#include <QFileDialog>
#include <QStackedWidget>
#include <QToolTip>
#include <QMessageBox>
#include <QLockFile>
#include <QWindow>
#include <QStyle>
#include <QPainter>
#include <QStyleOptionButton>
#include <QTabBar>
#include <QHeaderView>
#include <QGridLayout>
#include <QProgressBar>
#include <QLabel>
#include <QKeyEvent>
#include <QLineEdit>
#include "shared/theme/SingleLevelPopupMenu.h"
#include <QListWidget>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QMouseEvent>
#include <array>
#include <tuple>
#include <cmath>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QThread>
#include <QLayout>
#include <QScreen>
#include <QSemaphore>
using namespace IndependentCalibrationTest;
template<class T>T *control(QWidget& page,const char *id){auto *w=page.findChild<T*>(id);check(w,"named independent UI control exists");return w;}
static double luminance(QColor color);
static void checkDarkSurfaces(WaterCalibrationPage &page, QTabWidget *tabs)
{
    page.setTheme(true, 100);
    auto *progress = control<QProgressBar>(page, "calibrationProgress");
    const int previousValue = progress->value();
    for (int view = 0; view <= tabs->count(); ++view) {
        if (view < tabs->count()) tabs->setCurrentIndex(view);
        else control<QPushButton>(page, "calibrationSectionButton2")->click();
        QApplication::processEvents();
        const auto image = page.grab().toImage();
        // Look for solid near-white blocks without mistaking light glyphs for surfaces.
        const int step = qRound(8 * image.devicePixelRatio());
        for (int y = 0; y + 2 * step < image.height(); y += step) {
            for (int x = 0; x + 2 * step < image.width(); x += step) {
                bool white = true;
                for (int dy = 0; dy <= 2 * step && white; dy += step)
                    for (int dx = 0; dx <= 2 * step && white; dx += step)
                        white = image.pixelColor(x + dx, y + dy).lightness() > 225;
                if (white) {
                    // A grid can land entirely on light glyphs in a dark header.
                    for (int dy=0; dy<=2*step && white; ++dy)
                        for (int dx=0; dx<=2*step && white; ++dx)
                            white=image.pixelColor(x+dx,y+dy).lightness()>225;
                    check(!white, "dark workspace has no solid bright background blocks");
                }
            }
        }
        for (auto *table : tabs->currentWidget()->findChildren<QTableWidget *>()) {
            if (!table->isVisible()) continue;
            const auto header = table->horizontalHeader()->grab().toImage();
            int dark = 0, light = 0;
            for (int y = 0; y < header.height(); ++y)
                for (int x = 0; x < header.width(); ++x) {
                    const int value = header.pixelColor(x,y).lightness();
                    dark += value < 90;
                    light += value > 140;
                }
            check(dark > header.width() * header.height() / 2 && light > 0,
                  "table headers have dark backgrounds and contrasting text");
        }
        if (view == 0) {
            for (int value : {0, progress->maximum() / 2}) {
                progress->setValue(value);
                const auto bar = progress->grab().toImage();
                check(bar.pixelColor(bar.width() * 3 / 4, bar.height() / 2).lightness() < 90,
                      "unfilled progress track remains dark");
            }
        }
    }
    if (previousValue < progress->minimum()) progress->reset();
    else progress->setValue(previousValue);
    control<QPushButton>(page, "calibrationSectionButton1")->click();
    tabs->setCurrentIndex(0);
    page.setTheme(false, 100);
}
static void reviewGesture(CalibrationReviewPlot& plot, QPointF from, QPointF to,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent press(QEvent::MouseButtonPress,from,plot.mapToGlobal(from),Qt::LeftButton,Qt::LeftButton,modifiers);
    QMouseEvent release(QEvent::MouseButtonRelease,to,plot.mapToGlobal(to),Qt::LeftButton,Qt::NoButton,modifiers);
    QApplication::sendEvent(&plot,&press);
    QApplication::sendEvent(&plot,&release);
}

static void restoredReviewSelection()
{
    Rig rig;
    rig.task();
    rig.stage(100,2,4,3500);
    auto snapshot = rig.service->view().project;
    const auto rows = snapshot.stages.first().samples.value(816);
    CalibrationFileStore store(rig.root.path());
    WaterCalibrationPage page(nullptr,rig.root.path(),rig.service);
    page.resize(1280,900);
    page.show();
    control<QTabWidget>(page,"calibrationWorkspaces")->setCurrentIndex(1);
    QApplication::processEvents();

    auto *plot = static_cast<CalibrationReviewPlot *>(control<QWidget>(page,"calibrationReviewPlot"));
    auto *position = control<QLabel>(page,"calibrationPointPosition");
    auto *recordId = control<QLabel>(page,"calibrationPointId");
    auto *recover = control<QPushButton>(page,"calibrationRecoverDraft");
    const auto load = [&](QVector<PeakRecord> samples) {
        snapshot.stages.first().samples[816] = std::move(samples);
        QString error;
        check(store.saveDraft(snapshot,&error),qPrintable(error));
        recover->click();
        rig.service->synchronize();
        QApplication::processEvents();
        check(!rig.service->view().error,"restore the replacement snapshot");
    };
    load(rows.mid(0,3));
    reviewGesture(*plot,plot->rect().topLeft(),plot->rect().bottomRight());
    control<QPushButton>(page,"calibrationNextPoint")->click();
    check(plot->selection().size()==3 && recordId->toolTip()==rows[1].feature.id,
          "box selection focuses the middle record before replacing the snapshot");
    load({rows[2],rows[3],rows[1]});
    check(plot->selection()==QSet<QString>{rows[1].feature.id,rows[2].feature.id} &&
          recordId->toolTip()==rows[1].feature.id && position->text()=="#3 (2/2)",
          "an equal-size, equal-revision snapshot remaps surviving selection and focus by ID");
    control<QPushButton>(page,"calibrationPreviousPoint")->click();
    check(recordId->toolTip()==rows[2].feature.id && position->text()=="#1 (1/2)",
          "box navigation follows the replacement snapshot's row order");

    auto replacement = rows.mid(3,4);
    replacement.first().feature.qualityFlags |= Session::Overflow;
    load(replacement);
    reviewGesture(*plot,QPoint(1,1),QPoint(1,1),Qt::ControlModifier);
    check(plot->selection()==QSet<QString>{replacement.first().feature.id} &&
          recordId->toolTip()==replacement.first().feature.id && position->text()=="#1 (1/4)",
          "Ctrl-click on empty space keeps the new first record after every selected ID disappears");

    auto *input = control<QLineEdit>(page,"calibrationExclusionReason");
    auto *exclude = control<QPushButton>(page,"calibrationExclude");
    auto *restore = control<QPushButton>(page,"calibrationRestore");
    for (bool excluded : {true,false}) {
        input->setText(excluded ? QStringLiteral("人工排除溢出点") : QStringLiteral("复核后恢复"));
        (excluded ? exclude : restore)->click();
        rig.service->synchronize();
        QApplication::processEvents();
        check(control<QLabel>(page,"calibrationPointStatus")->text()==(excluded ? QStringLiteral("● 人工排除") : QStringLiteral("● 保留")) &&
              control<QLabel>(page,"calibrationPointReason")->toolTip()==input->text() &&
              control<QLabel>(page,"calibrationPointQuality")->text()==QStringLiteral("质量无效"),
              "a quality-invalid sample shows its latest manual review status and reason");
        const auto *counts = control<QLabel>(page,"calibrationKpi0");
        check(counts && counts->text().endsWith(">3</span> / 4") && control<QLabel>(page,"calibrationKpi1")->text().endsWith(">1</span> / 0"),"a reviewed invalid point stays outside usable statistics");
    }
    load({});
    reviewGesture(*plot,QPoint(1,1),QPoint(1,1),Qt::ControlModifier);
    check(plot->selection().isEmpty() && position->text()=="0/0" && !exclude->isEnabled() && !restore->isEnabled(),
          "an empty snapshot clears focus and selection even after Ctrl-click");
}

void largeReview()
{
    Rig r;auto file=r.complete();auto project=file.project;project.wavelengthNm=816;
    for(auto& s:project.stages)s.samples.remove(1368);
    project.invalidateFits();project.stages.reserve(20);auto& stage=project.stages[0];
    stage.configuredMs=stage.effectiveMs=stage.wallMs=600000;
    for(int wave:project.wavelengths()) {
        const auto original=stage.samples[wave].first();const auto stream=calibrationUuid();auto& rows=stage.samples[wave];rows.clear();rows.reserve(24000);
        for(int i=0;i<24000;++i) {
            auto record=original;auto& f=record.feature;f.streamIdentity=stream;f.waveformSequence=quint64(i+1);f.cycleId=quint32(i+1);
            f.hostTimeUs=1700000000000000ULL+quint64(i)*25000;
            f.id=QString::fromLatin1(QCryptographicHash::hash((f.streamIdentity+'|'+QString::number(f.channel)+'|'+QString::number(f.waveformSequence)).toUtf8(),QCryptographicHash::Sha256).toHex());
            f.peak=i==10001?9.0:i==8?7.0:i==0?1.0:i==10002?2.123456789:2.0;rows.append(record);
        }
    }
    project.stages[1].samples[816].first().feature.qualityFlags |= Session::Overflow;
    for(int i=3;i<20;++i){auto next=ConcentrationStage::create(100*(i+1));next.note=QStringLiteral("中文长备注：软件模拟阶段，用于滚动和窄窗口验证");project.stages.append(next);}
    project.name=QStringLiteral("中文长任务名称：双波长软件模拟审核与原始记录完整性检查");
    check(project.fit().isEmpty(),"large UI fixture has a valid selected fit");
    std::cout<<"Large UI fixture created and fitted."<<std::endl;
    const double originalA=project.fits[816].parameters.a;
    CalibrationReviewPlot plot;plot.resize(1000,450);plot.setStage(stage,816);plot.show();QApplication::processEvents();
    // The unique high peak is at index 10001, omitted by the 3:1 display stride.
    const int line = plot.fontMetrics().height();
    const QRectF area=QRectF(plot.rect()).adjusted(8,2*line+8,-8,-2*line-8);
    const QPoint at(qRound(area.left()+double(10001)/23999*area.width()),
        qRound(area.bottom()-(9.0-0.36)/9.28*area.height()));
    reviewGesture(plot,at,at);check(plot.selection()==QSet<QString>{stage.samples[816][10001].feature.id},"click selects raw point omitted by display thinning");
    QElapsedTimer timer;timer.start();reviewGesture(plot,QPoint(1,1),QPoint(plot.width()-1,plot.height()-1));const auto selectMs=timer.elapsed();
    check(plot.selection().size()==24000,"rectangle selects all raw records, including points omitted by display thinning");
    ConcentrationStage unordered;
    unordered.samples[816]=stage.samples[816].mid(0,3);
    auto& unorderedRows=unordered.samples[816];
    for (int i=0;i<3;++i) unorderedRows[i].feature.peak=2;
    unorderedRows[0].feature.hostTimeUs=100;
    unorderedRows[1].feature.hostTimeUs=99;
    unorderedRows[2].feature.hostTimeUs=110;
    plot.setStage(unordered,816);
    const QPoint earliest(qRound(area.left()),qRound(area.center().y()));
    const auto pixels=plot.grab();
    check(pixels.toImage().pixelColor(earliest*pixels.devicePixelRatio())==QColor("#267fb4"),
          "the interior record with the earliest timestamp is drawn at the left axis");
    reviewGesture(plot,earliest,earliest);
    check(plot.selection()==QSet<QString>{unorderedRows[1].feature.id},"clock rollback record can be clicked");
    reviewGesture(plot,earliest-QPoint(4,4),earliest+QPoint(4,4));
    check(plot.selection()==QSet<QString>{unorderedRows[1].feature.id},"clock rollback record can be box-selected");
    unorderedRows[2].feature.hostTimeUs=std::numeric_limits<quint64>::max();
    unorderedRows[0].feature.peak=1;
    unorderedRows[1].feature.peak=3;
    plot.setStage(unordered,816);
    const auto fullSpan=plot.grab();
    const auto image=fullSpan.toImage();
    // 99 and 100 share a pixel column at this scale. Their distinct peaks separate them vertically.
    for (int i=0;i<3;++i) {
        const QPoint point(qRound(i==2 ? area.right() : area.left()),
                           qRound(area.bottom()-(unorderedRows[i].feature.peak-0.84)/2.32*area.height()));
        check(image.pixelColor(point*fullSpan.devicePixelRatio())==QColor("#267fb4"),
              "unsigned full-span timestamps draw at the expected endpoints");
        const QSet<QString> expected{unorderedRows[i].feature.id};
        reviewGesture(plot,point,point);
        check(plot.selection()==expected,"full-span timestamp point can be clicked");
        reviewGesture(plot,point-QPoint(4,4),point+QPoint(4,4));
        check(plot.selection()==expected,"full-span timestamp point can be box-selected");
    }
    const auto id=stage.samples[816][10001].feature.id;QString error;
    check(project.exclude(stage.id,816,{id},true,QStringLiteral("测试剔除抽稀未绘点"),&error),qPrintable(error));
    check(stage.statistics(816).raw==24000&&stage.statistics(816).used==23999&&stage.statistics(1368).used==0,"exclusion changes only selected wavelength statistics, never raw count");
    check(project.exclude(stage.id,816,{id},false,QStringLiteral("测试恢复原始记录"),&error)&&project.fit().isEmpty(),"restore full raw record and refit");
    check(project.fits[816].parameters.a==originalA,"display thinning and restored selection do not change full-data fit");
    std::cout<<"Full selection, exclusion and restored fit verified."<<std::endl;
    CalibrationFileStore store(r.root.path());check(store.saveDraft(project,&error),qPrintable(error));
    r.service->openProject(store.drafts().first(),true);r.service->synchronize();
    std::cout<<"Large UI draft saved and reopened."<<std::endl;
    plot.hide();
    WaterCalibrationPage page(nullptr,r.root.path(),r.service);page.resize(1280,1000);page.show();
    timer.restart();QApplication::processEvents();const auto initialMs=timer.elapsed();
    check(control<QLabel>(page,"calibrationAcquisitionRsd")->text().endsWith("0.00%"),
          "outliers earlier than the final 30 seconds do not affect restored stage RSD");
    auto *tabs=control<QTabWidget>(page,"calibrationWorkspaces");tabs->setCurrentIndex(1);
    QApplication::processEvents();
    auto *reviewPlot = static_cast<CalibrationReviewPlot *>(control<QWidget>(page,"calibrationReviewPlot"));
    auto *count = control<QLabel>(page,"calibrationSelectedCount");
    auto *position = control<QLabel>(page,"calibrationPointPosition");
    auto *recordId = control<QLabel>(page,"calibrationPointId");
    auto *status = control<QLabel>(page,"calibrationPointStatus");
    auto *reason = control<QLabel>(page,"calibrationPointReason");
    auto *previous = control<QPushButton>(page,"calibrationPreviousPoint");
    auto *next = control<QPushButton>(page,"calibrationNextPoint");
    auto *input = control<QLineEdit>(page,"calibrationExclusionReason");
    auto *exclude = control<QPushButton>(page,"calibrationExclude");
    auto *restore = control<QPushButton>(page,"calibrationRestore");
    const auto& rows = stage.samples[816];
    check(position->text()=="#1 (1/24000)" && recordId->toolTip()==rows.first().feature.id &&
          !previous->isEnabled() && next->isEnabled(),"first raw sample is focused and selected on load");
    next->click();
    check(position->text()=="#2 (2/24000)" && reviewPlot->selection()==QSet<QString>{rows[1].feature.id},
          "next advances the single selection through the entire lane");
    previous->click();
    check(position->text()=="#1 (1/24000)" && !previous->isEnabled(),"previous stops at the first sample");

    const auto lineHeight = reviewPlot->fontMetrics().height();
    const auto box = QRectF(reviewPlot->rect()).adjusted(8,2*lineHeight+8,-8,-2*lineHeight-8);
    const QPointF high(box.left()+10001.0/23999*box.width(),box.bottom()-(9.0-0.36)/9.28*box.height());
    reviewGesture(*reviewPlot,box.topLeft(),box.bottomRight());
    check(reviewPlot->selection().size()==24000 && count->text()==QStringLiteral("已选 24000 条"),
          "dragging across the plot selects all raw records");
    reviewGesture(*reviewPlot,box.topLeft(),QPointF(box.right(),box.center().y()));
    const QSet<QString> peaks{rows[8].feature.id,id};
    check(reviewPlot->selection()==peaks && position->text()=="#9 (1/2)" && !previous->isEnabled(),
          "sparse rectangle starts navigation at its first raw point");
    next->click();
    check(reviewPlot->selection()==peaks && count->text()==QStringLiteral("已选 2 条") &&
          position->text()=="#10002 (2/2)" && !next->isEnabled() && recordId->toolTip()==id,
          "next inspects the second nonadjacent raw point without changing the rectangle");
    previous->click();
    check(position->text()=="#9 (1/2)" && reviewPlot->selection()==peaks,"previous preserves the rectangle");
    check(input->text().isEmpty() && input->placeholderText()==QStringLiteral("人工排除原因（可选）"),"optional exclusion reason");
    for (bool excluded : {true,false}) {
        (excluded ? exclude : restore)->click();
        r.service->synchronize(); QApplication::processEvents();
        const auto checked = r.service->view().project.stages.first();
        check(checked.operations.last().reason.isEmpty() && checked.statistics(816).excluded==(excluded ? 2 : 0) &&
              checked.isExcluded(id)==excluded && checked.isExcluded(rows[8].feature.id)==excluded &&
              status->text()==(excluded ? QStringLiteral("● 人工排除") : QStringLiteral("● 保留")) &&
              reviewPlot->selection()==peaks,"batch review updates the selected IDs, counts and current status");
        const auto *counts = control<QLabel>(page,"calibrationKpi0");
        check(counts && counts->text().endsWith(excluded ? ">23998</span> / 24000" : ">24000</span> / 24000") && control<QLabel>(page,"calibrationKpi1")->text().endsWith(excluded ? ">2</span>" : "0 / 0"),
              "the statistics cell displays raw, valid, invalid, excluded and used counts after each batch review");
    }
    reviewGesture(*reviewPlot,high,high);
    check(reviewPlot->selection()==QSet<QString>{id} && count->text()==QStringLiteral("已选 1 条") &&
          position->text()=="#10002 (10002/24000)" && recordId->toolTip()==id &&
          control<QLabel>(page,"calibrationPointPeak")->text()==QStringLiteral("峰值 R 9") &&
          control<QLabel>(page,"calibrationPointTime")->toolTip()=="2023-11-15 06:17:30.025",
          "clicking a thinned point replaces the rectangle and displays its raw ID, peak and Beijing time");
    input->setText(QStringLiteral("离群峰"));
    exclude->click(); r.service->synchronize(); QApplication::processEvents();
    const auto pointColor = [&] {
        const auto pixmap = reviewPlot->grab();
        return pixmap.toImage().pixelColor(high.toPoint()*pixmap.devicePixelRatio());
    };
    check(status->property("tone")=="warning" && status->text()==QStringLiteral("● 人工排除") && reason->toolTip()==input->text() &&
          pointColor()==QColor("#9b9da3"),"current point immediately shows its exclusion reason and grey fill");
    input->clear();
    restore->click(); r.service->synchronize(); QApplication::processEvents();
    check(status->text()==QStringLiteral("● 保留") && reason->toolTip()==QStringLiteral("—") &&
          pointColor()==QColor("#267fb4"),"restoring a point clears its exclusion reason and restores the blue fill");
    reviewGesture(*reviewPlot,box.topRight(),box.topRight());
    check(reviewPlot->selection().isEmpty() && count->text()==QStringLiteral("已选 0 条") && !exclude->isEnabled(),
          "clicking empty space clears the selection");
    next->click();
    check(position->text()=="#10003 (10003/24000)" && reviewPlot->selection()==QSet<QString>{rows[10002].feature.id},
          "navigation from an empty selection resumes at the focus");

    auto *strip = control<QFrame>(page,"calibrationPointDetails");
    auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
    for (const auto scene : {std::tuple{1280,900,100}, {900,1000,130}}) for (bool dark : {false,true}) {
        const auto [width,height,scale] = scene;
        page.setTheme(dark,scale); page.setFixedSize(width,height); QApplication::processEvents();
        QApplication::processEvents();
        const auto dimensions = QStringLiteral("populated review %1x%2 scale %3 dark %4 scroll %5/%6 viewport %7x%8").arg(width).arg(height)
            .arg(scale).arg(dark).arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum())
            .arg(scroll->viewport()->width()).arg(scroll->viewport()->height());
        check(scroll->horizontalScrollBar()->maximum()==0 && scroll->verticalScrollBar()->maximum()==0,
              qPrintable(dimensions));
        const auto bounds = scroll->widget()->contentsRect().marginsRemoved(scroll->widget()->layout()->contentsMargins());
        check(reviewPlot->x()==bounds.left() && reviewPlot->width()==bounds.width() &&
              reviewPlot->x()==strip->x() && reviewPlot->width()==strip->width() &&
              reviewPlot->geometry().bottom()<strip->y() && strip->geometry().bottom()<input->y(),
              "full-width scatter is directly above the detail strip and review actions");
        auto *peak = control<QLabel>(page,"calibrationPointPeak");
        auto *metadata = control<QFrame>(page,"calibrationPointMetadata");
        check(peak->geometry().bottom() < metadata->y() && peak->width() >= peak->sizeHint().width() &&
              peak->text() == QStringLiteral("峰值 R %1").arg(rows[10002].feature.peak,0,'g',10),
              "peak is displayed in full above the metadata strip");
        const auto peakPixels = peak->grab().toImage();
        const QColor paper = peakPixels.pixelColor(peakPixels.width()/2, 1);
        const double light = luminance(paper) + 0.05;
        double contrast = 1;
        for (int y=peakPixels.height()/4; y<3*peakPixels.height()/4; ++y)
            for (int x=peakPixels.width()/8; x<7*peakPixels.width()/8; ++x) {
                const double ink = luminance(peakPixels.pixelColor(x,y)) + 0.05;
                contrast = std::max(contrast, std::max(light / ink, ink / light));
            }
        check(contrast >= 4.5, "peak text meets 4.5:1 contrast in both themes");
        check(recordId->toolTip()==rows[10002].feature.id, "full record ID remains available");
        check(status->property("tone")=="kept" && !status->wordWrap(), "retained status is a single-line semantic chip");
        auto *first = control<QLabel>(page,"calibrationKpi0");
        int right = -1;
        for (int i=0; i<5; ++i) {
            auto *value = page.findChild<QLabel *>(QStringLiteral("calibrationKpi%1").arg(i));
            check(value && value->isVisible() && !value->wordWrap() && value->y()==first->y() &&
                  value->x()>right && value->width()>=value->minimumSizeHint().width(), "five KPI groups fit one row");
            right = value->geometry().right();
        }
        check(std::abs(input->palette().color(QPalette::PlaceholderText).lightness()-input->palette().color(QPalette::Base).lightness())>50,
              "exclusion reason placeholder remains readable in both themes");
    }
    auto *stagePicker = control<QComboBox>(page,"calibrationReviewStage");
    stagePicker->setCurrentIndex(1);
    check(position->text()=="#1 (1/4)" && status->property("tone")=="invalid" && status->text()==QStringLiteral("● 质量无效") &&
          control<QLabel>(page,"calibrationPointQuality")->text()==QStringLiteral("质量无效") &&
          reason->toolTip()==project.stages[1].samples[816].first().feature.invalidReason(),
          "switching stages focuses even a quality-invalid first sample and explains its status");
    for (int i=1; i<4; ++i) next->click();
    check(position->text()=="#4 (4/4)" && !next->isEnabled(),"single navigation stops at the last raw sample");
    stagePicker->setCurrentIndex(0);
    CalibrationFile longFile;const auto longName=QStringLiteral("中文文件名_双波长定标_用于正式录制前核对_").repeated(4);
    check(store.copy(file.filename,longName,longFile,&error),qPrintable(error));
    r.service->refreshFiles();r.service->selectFile(longFile.filename);r.service->synchronize();QApplication::processEvents();
    QJsonObject snapshot;check(r.service->prepare(snapshot,&error),qPrintable(error));QApplication::processEvents();
    page.layout()->activate();QApplication::processEvents();
    auto *currentLabel=control<QLabel>(page,"calibrationCurrentFile");const auto current=currentLabel->toolTip();
    check(current.contains(QFileInfo(longFile.filename).fileName())&&current.contains(QStringLiteral("本次录制参数已固定")),"long Chinese selected filename remains explicit while Session is locked");
    check(currentLabel->text()==QStringLiteral(".vcal 已就绪") && !currentLabel->wordWrap(),"ready badge stays on one line");
    r.service->finish();r.service->selectFile("missing.vcal");r.service->synchronize();QApplication::processEvents();
    check(r.service->view().error&&!control<QLabel>(page,"calibrationStatus")->text().isEmpty(),"invalid file selection has a visible failure reason");
    r.service->exclude(stage.id,816,{id},true,QStringLiteral("检查过期拟合提示"));r.service->synchronize();QApplication::processEvents();
    check(control<QLabel>(page,"calibrationFitLine")->toolTip().contains(QStringLiteral("尚未生成拟合结果")) &&
          !control<QComboBox>(page,"calibrationFitComparison")->isEnabled(),
          "editing raw review state invalidates the previous fitted revision");
    r.pair(2,4);r.service->startStage(3);r.service->synchronize();check(r.service->view().acquiring,"large task can acquire a fresh stage while its review is visible");
    std::atomic<bool> done{false};std::thread producer([&]{for(int i=0;i<500;++i){++r.now;r.pair(2,4);QThread::msleep(1);}done=true;});
    QElapsedTimer pump;pump.start();qint64 maximumPumpMs=0;
    while(!done){QApplication::processEvents(QEventLoop::AllEvents,10);maximumPumpMs=std::max(maximumPumpMs,pump.restart());QThread::msleep(1);}
    producer.join();r.service->synchronize();
    const auto acquired=r.service->view().project.stages[3];
    check(acquired.samples[816].size()==500&&acquired.samples[1368].isEmpty(),"visible review retains the selected lane only");
    std::cout<<"Visible UI acquisition: max_event_pump_ms="<<maximumPumpMs<<" diagnostics="<<QJsonDocument(r.service->diagnostics()).toJson(QJsonDocument::Compact).constData()<<std::endl;
    r.bus.setDevice(false,{});r.service->synchronize();QApplication::processEvents();
    check(!r.service->view().acquiring&&r.service->view().project.stages[3].status=="paused","disconnect visibly pauses a running stage without false completion");
    check(control<QLabel>(page,"calibrationConnectionBadge")->text()==QStringLiteral("● 离线"),"offline state is explicit");
    tabs->setCurrentIndex(0);QApplication::processEvents();check(control<QTableWidget>(page,"calibrationStages")->rowCount()==20,"all concentration stages remain accessible");
    r.task(); QApplication::processEvents();
    check(position->text()=="0/0" && recordId->toolTip()==QStringLiteral("—") &&
          !previous->isEnabled() && !next->isEnabled() && !exclude->isEnabled() && !restore->isEnabled(),
          "opening a task without stages clears the detail strip and disables navigation and review actions");
    page.setTheme(false,100);page.close();plot.close();
    std::cout<<"SOFTWARE_SIMULATION_ONLY: review_raw_per_lane=24000 rectangle_select_ms="<<selectMs<<" initial_refresh_ms="<<initialMs<<'\n';
}
static void restoredStageEditors()
{
    Rig rig;
    rig.task(816,QStringLiteral("ppmv·m"),37.5);
    rig.service->addStage(100,2500,"original");
    rig.service->synchronize();
    const auto draft=CalibrationFileStore(rig.root.path()).drafts().first();
    WaterCalibrationPage page(nullptr,rig.root.path(),rig.service);
    page.show();
    auto *path=control<QDoubleSpinBox>(page,"calibrationCellPathM");
    auto *wave=control<QComboBox>(page,"calibrationTaskWave");
    path->setValue(12);
    wave->setCurrentIndex(wave->findData(1368));
    control<QPushButton>(page,"calibrationCreateTask")->click();
    rig.service->synchronize(); QApplication::processEvents();
    check(path->isReadOnly() && path->value()==0.10,"in-situ task uses the fixed optical path");
    rig.service->openProject(draft,true);
    rig.service->synchronize(); QApplication::processEvents();
    check(wave->currentData().toInt()==816 && !path->isReadOnly() && path->value()==37.5,
          "restoring a remote-sensing draft overrides the cached path");
    auto *seconds=control<QDoubleSpinBox>(page,"calibrationStageSeconds");
    check(seconds->value()==2.5 && seconds->cleanText()==seconds->locale().toString(2.5,'f',1),
          "restored millisecond duration displays compact fractional seconds");
    control<QLineEdit>(page,"calibrationStageNote")->setText("revised note");
    control<QPushButton>(page,"calibrationEditStage")->click();
    rig.service->synchronize(); QApplication::processEvents();
    const auto edited=rig.service->view().project.stages.first();
    check(edited.configuredMs==2500 && edited.note=="revised note","editing only a note retains the original milliseconds");
    const auto draftId=rig.service->view().project.id;
    path->setValue(12);
    wave->setCurrentIndex(wave->findData(1368));
    auto *drafts=control<QComboBox>(page,"calibrationDrafts");
    drafts->setCurrentIndex(drafts->findData(draft));
    check(drafts->currentData().toString()==draft,"restore targets the active draft on disk");
    control<QPushButton>(page,"calibrationRecoverDraft")->click();
    rig.service->synchronize(); QApplication::processEvents();
    check(rig.service->view().project.id==draftId && wave->currentData().toInt()==816 &&
          !path->isReadOnly() && path->value()==37.5,"explicitly restoring the same task reloads its wavelength and path");
    wave->setCurrentIndex(wave->findData(1368));
    wave->setCurrentIndex(wave->findData(816));
    control<QPushButton>(page,"calibrationCreateTask")->click();
    rig.service->synchronize();
    const auto created=rig.service->view().project;
    check(!created.id.isEmpty() && created.id!=draftId && created.wavelengthNm==816 && created.cellPathM==37.5,
          "new task has a fresh ID and uses the wavelength and path of the explicitly restored draft");
}
static void fitGridGeometry()
{
    Rig rig;
    auto project = rig.complete(QStringLiteral("ppmv·m"), 10).project;
    project.name = QStringLiteral("双波长定标");
    constexpr double slope816 = 20000000.0;
    constexpr double intercept816 = 1e-5;
    for (int i = 0; i < project.stages.size(); ++i) {
        auto& stage = project.stages[i];
        stage.concentration = 100 + 50 * i;
        const double peak816 = (project.referenceConcentration(816, stage) - intercept816) / slope816;
        for (auto& sample : stage.samples[816]) sample.feature.peak = peak816;
        for (auto& sample : stage.samples[1368]) sample.feature.peak = stage.concentration / 800.0;
    }
    check(project.fit().isEmpty(), "fit mixed-length dual-wavelength fixture");
    check(std::abs(project.fits.value(816).parameters.b - intercept816) < 1e-10,
          "816 nm fit recovers its explicit small intercept");
    CalibrationFile dual, single;
    CalibrationFileStore store(rig.root.path());
    QString error;
    if (!store.generate(project, project.name, dual, &error)) check(false, qPrintable(error));
    project.wavelengthNm = 1368;
    project.name = QStringLiteral("原位定标");
    project.invalidateFits();
    for (auto& stage : project.stages) stage.samples.remove(816);
    check(project.fit().isEmpty(), "fit single-wavelength fixture");
    if (!store.generate(project, project.name, single, &error)) check(false, qPrintable(error));
    rig.service->refreshFiles();
    rig.service->selectFile(dual.filename);
    rig.service->synchronize();

    WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
    page.resize(1280, 900);
    page.show();
    auto *tabs = control<QTabWidget>(page, "calibrationWorkspaces");
    tabs->setCurrentIndex(3);
    auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
    auto *files = control<QComboBox>(page, "calibrationFiles");
    auto *card = control<QFrame>(page, "calibrationFitCard");
    for (int width : {1280, 900}) {
        page.setFixedSize(width, width == 1280 ? 900 : 1000);
        std::array<QPair<int, int>, 4> columns;
        for (int scene = 0; scene < 3; ++scene) {
            const bool both = scene < 2;
            page.setTheme(scene == 1, width == 1280 ? 100 : 130);
            files->setCurrentIndex(files->findData(both ? dual.filename : single.filename));
            QApplication::processEvents();
            rig.service->synchronize();
            for (int i = 0; i < 4; ++i) QApplication::processEvents();
            auto *grid = qobject_cast<QGridLayout *>(card->layout());
            check(card->isVisible() && grid && grid->columnCount() == 4, "one four-column fit grid");
            constexpr std::array roles{"calibrationFormula", "calibrationRange", "calibrationR2", "calibrationRmse"};
            for (int col = 0; col < 4; ++col) {
                auto *item = grid->itemAtPosition(0, col);
                check(item && item->widget(), "shared fit column header");
                auto *heading = item->widget();
                const auto span = [&](QWidget *cell) {
                    return qMakePair(cell->mapTo(&page, QPoint()).x(), cell->width());
                };
                if (scene == 0) columns[col] = span(heading);
                check(span(heading) == columns[col], "column boundaries stay fixed across file and theme changes");
                if (col > 0) check(columns[col].first >= columns[col-1].first + columns[col-1].second,
                                   "adjacent fit columns never overlap");
                const auto cells = card->findChildren<QLabel *>(roles[col]);
                check(cells.size() == (both ? 2 : 1), "each channel supplies all four fit columns");
                for (auto *cell : cells) {
                    check(span(cell) == columns[col], "each channel aligns exactly with its shared header");
                    check(cell->text() == cell->fontMetrics().elidedText(cell->toolTip(), Qt::ElideRight,
                                                                        cell->contentsRect().width()),
                          "fit cell displays the available prefix and preserves the full value");
                }
            }
            const auto formulas = card->findChildren<QLabel *>("calibrationFormula");
            if (both) {
                check(formulas.front()->toolTip().contains("e-") && !formulas.back()->toolTip().contains("e-"),
                      "dual fixture mixes scientific and short formulas");
                if (width == 900) check(formulas.front()->text().endsWith(QChar(0x2026)), "narrow long formula elides");
            }
            check(scroll && scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0,
                  "fit grid stays within the workspace");
        }
    }
}

static void hoverFileRow(QWidget& windowWidget, QWidget *row)
{
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
    windowWidget.setAttribute(Qt::WA_AlwaysShowToolTips);
    const auto local = row->rect().center();
    const auto global = row->mapToGlobal(local);
    QCursor::setPos(global);
    // The isolated Windows desktop can deny pointer warps. Move the test window under its pointer.
    if (QCursor::pos() != global) windowWidget.move(windowWidget.pos() + QCursor::pos() - global);
    QApplication::processEvents();
    auto *window = windowWidget.windowHandle();
    const auto point = row->mapToGlobal(local);
    const auto windowPoint = window->mapFromGlobal(point);
    for (const QPoint offset : {QPoint(0, -row->height()), QPoint()}) {
        QMouseEvent move(QEvent::MouseMove, windowPoint + offset, point + offset, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(window, &move);
    }
    QEventLoop hover;
    QTimer::singleShot(row->style()->styleHint(QStyle::SH_ToolTip_WakeUpDelay, nullptr, row) + 350, &hover, &QEventLoop::quit);
    hover.exec();
}

static void checkFileHover(QWidget& page, QWidget *row, const QString& fullName, bool dark)
{
    const auto position = page.pos();
    const auto restore = qScopeGuard([&, cursor = QCursor::pos()] { page.move(position); QCursor::setPos(cursor); });
    hoverFileRow(page, row);
    if (fullName.isEmpty()) {
        check(!QToolTip::isVisible(), "hovering a short filename produces no bubble");
        return;
    }
    QLabel *tip = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *label = qobject_cast<QLabel *>(widget); label && label->isVisible() && label->windowType() == Qt::ToolTip)
            tip = label;
    check(tip && tip->text() == fullName, "hovering a truncated row displays its complete filename");
    const auto image = tip->grab().toImage();
    const auto x = image.width()/2;
    const auto background = QColor(dark ? "#2D2D2D" : "#FDFDFC");
    const auto border = QColor(dark ? "#474747" : "#E8E8E8");
    check(image.pixelColor(x, qRound(4 * image.devicePixelRatio())) == background &&
          image.pixelColor(x, 0) == border &&
          tip->palette().color(QPalette::ToolTipText) == QColor(dark ? "#FFFFFF" : "#000000") &&
          tip->font().pixelSize() == 16, "hovered tooltip matches main-window background, border, text and font");
    QToolTip::hideText();
}

static QFrame *visibleAppTooltip()
{
    for (auto *widget : QApplication::topLevelWidgets()) {
        if (widget->objectName() == "appTooltipPopup" && widget->isVisible())
            return qobject_cast<QFrame *>(widget);
    }
    return nullptr;
}

static void mainWindowFileHover()
{
    Rig rig;
    const QString shortName = QStringLiteral("短");
    const QString longName = QStringLiteral("跨批次连续水汽观测归档").repeated(4);
    for (const auto& name : {shortName, longName})
        rig.service->generateManualFile(name, 816, "CL = (2R + 1) ppmv·m");
    rig.service->synchronize();

    QSettings("VaporView", "MainWindow").setValue("dark_theme_enabled", false);
    const auto restoreCursor = qScopeGuard([cursor = QCursor::pos()] { QCursor::setPos(cursor); });
    MainWindow window(nullptr, rig.service);
    window.resize(1280, 900);
    window.show();
    auto *page = control<QWidget>(window, "waterCalibrationPage");
    control<QStackedWidget>(window, "mainPageStack")->setCurrentWidget(page);
    control<QPushButton>(*page, "calibrationPageSelectorButton4")->click();
    auto *list = control<QListWidget>(*page, "calibrationFileList");
    for (bool dark : {false, true}) {
        if (dark) check(QMetaObject::invokeMethod(&window, "onToggleTheme"), "main window can switch themes");
        for (const auto& name : {longName, shortName}) {
            const auto filename = QStringLiteral("816nm_%1.vcal").arg(name);
            const auto matches = list->model()->match(list->model()->index(0, 0), Qt::AccessibleTextRole, filename, 1, Qt::MatchExactly);
            check(matches.size() == 1, "main window lists the isolated calibration fixture");
            list->setCurrentRow(matches.first().row());
            rig.service->synchronize();
            QApplication::processEvents();
            auto *row = list->itemWidget(list->currentItem());
            const bool truncated = name == longName;
            check(row->isVisible() && control<QLabel>(*row, "calibrationFileName")->text().endsWith(QChar(0x2026)) == truncated,
                  "main-window hover target has the expected actual elision");
            hoverFileRow(window, row);
            auto *popup = visibleAppTooltip();
            check(!QToolTip::isVisible(), "main-window file rows never open a native tooltip");
            if (!truncated) {
                check(!popup, "short filename dismisses the previous custom bubble and opens none");
                continue;
            }
            check(popup && popup->windowType() == Qt::ToolTip, "long filename opens the main window's custom tooltip frame");
            auto *text = control<QLabel>(*popup, "appTooltipText");
            check(text->isVisible() && text->text() == filename, "custom tooltip shows the complete filename");
            const auto image = popup->grab().toImage();
            const QColor background = image.pixelColor(image.width()/2, qRound(4 * image.devicePixelRatio()));
            const QColor foreground = text->palette().color(QPalette::WindowText);
            check(background == QColor(dark ? "#2D2D2D" : "#FDFDFC") && foreground == QColor(dark ? "#FFFFFF" : "#000000"),
                  "actual bubble fill and text match the main-window theme");
            const auto luminance = [](QColor c) {
                const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
                return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
            };
            const auto fg = luminance(foreground), bg = luminance(background);
            const double contrast = (std::max(fg, bg) + 0.05) / (std::min(fg, bg) + 0.05);
            check(contrast >= (dark ? 13.7 : 20.6), "custom tooltip preserves the expected light and dark text contrast");
        }
    }
}

static void fileWorkspace()
{
    Rig rig;
    const QString longName = QStringLiteral("现场长光程水汽定标参数_连续观测复核与跨批次重复性验证_十二月归档版本");
    const auto generate = [&](int wave, const QString& name) {
        rig.service->createProject(name, QStringLiteral("ppmv·m"), wave, wave == 816 ? 100.0 : 0.1);
        rig.service->synchronize();
        const int step = wave == 816 ? 100 : 40;
        rig.stage(step, 2, 4);
        rig.stage(2 * step, 4, 8);
        rig.stage(3 * step, 6, 12);
        const auto fitted = rig.service->view().project.stages;
        rig.stage(999, 10, 20);
        rig.service->confirmReview();
        rig.service->fitProject({fitted[0].id, fitted[1].id, fitted[2].id});
        rig.service->generateFile(name);
        rig.service->synchronize();
    };
    generate(816, QStringLiteral("实验室标准定标"));
    const auto primary = rig.service->view().files.value(0);
    check(!primary.isEmpty(), "measured fixture created");
    generate(1368, longName);
    rig.service->selectFile(primary);
    rig.service->synchronize();
    WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
    page.resize(1280,900);
    page.show();
    auto *tabs = control<QTabWidget>(page, "calibrationWorkspaces");
    tabs->setCurrentIndex(3);
    auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
    auto *combo = control<QComboBox>(page, "calibrationFiles");
    auto *list = control<QListWidget>(page, "calibrationFileList");
    const int first = combo->findData(primary);
    check(scroll && first >= 0 && list->count() == 2, "file library populated");
    struct Scene { int width, scale; bool dark, longName; };
    for (const Scene scene : {Scene{1280,100,false,false}, {1280,100,true,false}, {1280,100,false,true},
                              {900,130,false,false}, {900,100,false,true}, {1280,130,true,false}}) {
        const bool narrow = scene.width == 900;
        page.resize(scene.width, narrow ? 1000 : 900);
        page.setTheme(scene.dark, scene.scale);
        const int row = scene.longName ? 1 - first : first;
        if (scene.longName) list->setCurrentRow(row);
        else combo->setCurrentIndex(row);
        QApplication::processEvents();
        rig.service->synchronize();
        for (int i = 0; i < 4; ++i) QApplication::processEvents();
        check(list->currentRow() == row && combo->currentIndex() == row &&
              rig.service->view().selected.filename == primary, "browsing and applying a file are independent");
        auto *rowWidget = list->itemWidget(list->item(row));
        const auto fullName = combo->itemText(row);
        check(rowWidget->findChildren<QLabel *>("calibrationWavelengthPill").size() == 1 &&
              control<QLabel>(*rowWidget,"calibrationWavelengthPill")->text() == fullName.section('_',0,0) &&
              !control<QLabel>(*rowWidget,"calibrationFileName")->text().startsWith(fullName.section('_',0,0)) &&
              list->item(row)->toolTip() == (control<QLabel>(*rowWidget, "calibrationFileName")->text().endsWith(QChar(0x2026)) ? fullName : QString()),
              "filename tooltip appears only for a truncated list item");
        auto *title = control<QLabel>(page, "calibrationDetailFileName");
        check(title->toolTip() == (title->text().endsWith(QChar(0x2026)) ? fullName : QString()) && control<QLabel>(page, "calibrationDetailCurrentPill")->isVisible() == (row == first),
              "detail header follows the candidate and identifies the active file");
        if (scene.longName) check(title->text().endsWith(QChar(0x2026)), "long candidate title elides to the right");
        if (scene.width == 1280 && scene.scale == 100 && !scene.longName) {
            check(title->toolTip().isEmpty() && list->item(row)->toolTip().isEmpty(), "short filename has no redundant tooltip");
            checkFileHover(page, rowWidget, {}, scene.dark);
            const auto longRow = 1 - row;
            checkFileHover(page, list->itemWidget(list->item(longRow)), combo->itemText(longRow), scene.dark);
        }
        QStringList stages;
        for (auto *label : control<QFrame>(page,"calibrationStagePillFrame")->findChildren<QLabel *>())
            if (label->property("stagePill").toBool()) stages << label->text();
        const auto expectedStages = scene.longName ? QStringList{"40 ppmv","80 ppmv","120 ppmv"}
                                                   : QStringList{"100 ppmv","200 ppmv","300 ppmv"};
        check(stages == expectedStages, "candidate chips contain exactly the stages used by its fit");
        check(control<QLabel>(page,"calibrationFormula")->text() ==
              (scene.longName ? QStringLiteral("C = 1 × R + 0") : QStringLiteral("C = 5000 × R + 0")),
              "formula gives the candidate's measured slope and intercept");
        const auto visible = scroll->viewport();
        const auto rect = [&](QWidget *w){ return QRect(w->mapTo(visible,QPoint()),w->size()); };
        const auto select = rect(control<QPushButton>(page,"calibrationSelectFile"));
        const auto fileTitle = rect(title);
        const auto footer = rect(control<QWidget>(page,"calibrationFileFooter"));
        check(scroll->verticalScrollBar()->maximum() == 0 && scroll->horizontalScrollBar()->maximum() == 0 &&
              visible->rect().contains(footer), "workspace and footer fit without external scrolling");
        for (const char *id : {"calibrationSelectFile", "calibrationInspectFile", "calibrationRevise", "calibrationCopyFile",
                               "calibrationDeleteFile", "calibrationGenerate", "calibrationRefreshFiles", "calibrationBrowseFile",
                               "calibrationManualImport", "calibrationReplay"}) {
            auto *button = control<QPushButton>(*scroll, id);
            check(button->isVisible(), qPrintable(button->objectName() + " is visible in file detail mode"));
            check(visible->rect().contains(rect(button)) && button->width() >= button->minimumSizeHint().width(),
                  qPrintable(button->objectName() + " toolbar actions fit within the workspace"));
        }
        check(!select.intersects(fileTitle), "action group never overlaps the filename");
        if (narrow && scene.scale == 130)
            check(select.top() > fileTitle.bottom(), "narrow large-font actions wrap below the filename");
        if (!narrow && scene.scale == 100)
            check(qAbs(select.center().y()-fileTitle.center().y()) <= 2, "wide toolbar shares one row");
        auto *grid = qobject_cast<QGridLayout *>(control<QWidget>(page,"calibrationMetadata")->layout());
        check(grid && grid->itemAtPosition(narrow || scene.scale == 130 ? 1 : 0, narrow || scene.scale == 130 ? 1 : 3),
              "metadata uses four columns or two rows at compact widths");
    }
    // Use the loaded candidate so asynchronous file replacement cannot mask layout shifts.
    for (int width : {900, 1280}) {
        tabs->setCurrentIndex(0);
        page.setTheme(false, 100);
        page.resize(width, 900);
        check(VaporViewTest::stableFirstFrame("calibration files", scroll->widget(),
                                              [&] { tabs->setCurrentIndex(3); }, [&] {
            auto *metadata = control<QWidget>(page, "calibrationMetadata");
            auto *grid = static_cast<QGridLayout *>(metadata->layout());
            auto metrics = VaporViewTest::cardGeometry(scroll, {metadata, control<QFrame>(page, "calibrationStagePillFrame")});
            return metrics << (grid->itemAtPosition(0, 3) ? 4 : 2);
        }), "file metadata and stages must settle before display");
    }
    const auto other = combo->itemData(1 - first).toString();
    auto *selectFile = control<QPushButton>(page, "calibrationSelectFile");
    combo->setCurrentIndex(1 - first);
    combo->setCurrentIndex(first);
    check(selectFile->isEnabled() && control<QFrame>(page, "calibrationFitCard")->isVisible() &&
          control<QLabel>(page, "calibrationFormula")->text() == QStringLiteral("C = 5000 × R + 0"),
          "validated cache hit displays and enables the exact candidate synchronously");
    control<QPushButton>(page, "calibrationInspectFile")->click();
    check(!selectFile->isEnabled(), "forced inspection disables selection");
    combo->setCurrentIndex(1 - first);
    const auto manual = QStringLiteral("CL = (6895.123456789012R − 1364.123456789) ppmv·m");
    rig.service->generateManualFile(QStringLiteral("手工输入"), 1368, manual);
    const auto settle = [&] {
        QApplication::processEvents();
        rig.service->synchronize();
        for (int i = 0; i < 4; ++i) QApplication::processEvents();
    };
    settle();
    auto *card = control<QFrame>(page, "calibrationFitCard");
    auto *empty = control<QLabel>(page, "calibrationDetailEmpty");
    check(combo->currentData() == other && card->isVisible() &&
          control<QLabel>(page,"calibrationFormula")->text() == QStringLiteral("C = 1 × R + 0"),
          "rapid switching followed by manual generation preserves the last non-active candidate");
    auto *activeRow = list->itemWidget(list->item(combo->findData(primary)));
    auto *wavePill = control<QLabel>(*activeRow, "calibrationWavelengthPill");
    check(control<QLabel>(*activeRow, "calibrationCurrentPill")->isVisible() &&
          wavePill->isVisible() && wavePill->text() == "816nm",
          "discarding an outstanding inspection preserves the active row's verified identity after a list rebuild");

    auto *rowName = control<QLabel>(*list->itemWidget(list->currentItem()), "calibrationFileName");
    rowName->setFixedWidth(120);
    page.setTheme(false, 100);
    QApplication::processEvents();
    const int smallHeight = list->currentItem()->sizeHint().height();
    const auto smallText = rowName->text();
    page.setTheme(false, 130);
    QApplication::processEvents();
    check(list->currentItem()->sizeHint().height() > smallHeight && rowName->text() != smallText &&
          rowName->text() == rowName->fontMetrics().elidedText(longName + ".vcal", Qt::ElideRight, rowName->contentsRect().width()),
          "changing font scale updates existing row height and elision at a fixed width");

    // The service reads drafts outside its state lock. Pause that I/O to fill the real command queue.
    QSemaphore reading, resume;
    const auto gate = QObject::connect(rig.service.get(), &CalibrationService::draftProgress, &page,
        [&](const QString& request, const QString&) {
            if (request == "queue-test") { reading.release(); resume.acquire(); }
        }, Qt::DirectConnection);
    rig.service->combineDrafts({"missing-first", "missing-second"}, "queue-test");
    check(reading.tryAcquire(1, 5000), "worker entered unlocked draft read");
    const auto actionsLocked = [&] {
        for (const char *id : {"calibrationSelectFile", "calibrationRevise", "calibrationCopyFile", "calibrationDeleteFile"})
            if (control<QPushButton>(page, id)->isEnabled()) return false;
        return true;
    };
    const auto before = control<QLabel>(page, "calibrationFormula")->text();
    const int unseen = combo->findText(QStringLiteral("1368nm_手工输入.vcal"));
    combo->setCurrentIndex(unseen);
    check(card->isVisible() && !empty->isVisible() && control<QWidget>(page, "calibrationMetadata")->isVisible() &&
          control<QFrame>(page, "calibrationStagePillFrame")->isVisible() && actionsLocked() &&
          control<QLabel>(page, "calibrationFormula")->text() == before, "uncached candidate retains the previous frame but cannot be applied");
    QEventLoop delay;
    QTimer::singleShot(250, &delay, &QEventLoop::quit);
    delay.exec();
    check(!card->isVisible() && empty->isVisible() && empty->text().contains(QStringLiteral("正在读取")) &&
          actionsLocked(), "slow inspection displays loading after the grace period");
    combo->setCurrentIndex(combo->findData(other));
    check(selectFile->isEnabled() && card->isVisible() && control<QLabel>(page, "calibrationFormula")->text() == before,
          "switching back from a delayed inspection uses the cached candidate immediately");
    for (int i = 0; i < 32; ++i) rig.service->refreshFiles();
    control<QPushButton>(page, "calibrationInspectFile")->click();
    check(empty->isVisible() && empty->text().contains(QStringLiteral("队列繁忙")) && !card->isVisible() && !selectFile->isEnabled(),
          "queue rejection leaves a retryable error instead of an outstanding inspection");
    QApplication::processEvents();
    auto *busyHint = control<QLabel>(page, "calibrationStatus");
    check(busyHint->isVisible() && busyHint->toolTip().contains(QStringLiteral("队列繁忙")), "busy feedback survives refresh in header");
    resume.release();
    rig.service->synchronize();
    QObject::disconnect(gate);
    control<QPushButton>(page, "calibrationInspectFile")->click();
    settle();
    check(card->isVisible() && !empty->isVisible(), "inspection succeeds after queue capacity returns");

    const int manualRow = combo->findText(QStringLiteral("1368nm_手工输入.vcal"));
    check(manualRow >= 0, "manual file is listed");
    auto *refresh = control<QPushButton>(page, "calibrationRefreshFiles");
    const auto manualBytes = read(combo->itemData(manualRow).toString());
    combo->setCurrentIndex(combo->findData(primary));
    settle();
    write(primary, manualBytes);
    refresh->click();
    check(card->isVisible() && !selectFile->isEnabled(), "refresh retains the old frame while verifying new parameters");
    settle();
    auto *row = list->itemWidget(list->currentItem());
    const auto actualName = QFileInfo(primary).fileName();
    const auto channels = card->findChildren<QLabel *>();
    auto *clFormula = control<QLabel>(page, "calibrationFormula");
    check(combo->currentData() == primary && card->isVisible() && clFormula->toolTip() == manual &&
          clFormula->text() == clFormula->fontMetrics().elidedText(manual, Qt::ElideRight, clFormula->contentsRect().width()) &&
          std::any_of(channels.begin(), channels.end(), [](auto *label){ return label->text().contains(QStringLiteral("1368 nm 原位")); }),
          "same-path refresh reads the replacement's actual channel and preserves the exact CL formula");
    check(!control<QLabel>(*row,"calibrationWavelengthPill")->isVisible() &&
          !control<QLabel>(page,"calibrationDetailWavelengthPill")->isVisible() &&
          !control<QLabel>(*row,"calibrationCurrentPill")->isVisible() &&
          !control<QLabel>(page,"calibrationDetailCurrentPill")->isVisible() &&
          control<QLabel>(*row,"calibrationFileName")->text().startsWith("816nm_") &&
          control<QLabel>(page,"calibrationDetailFileName")->text() == control<QLabel>(page,"calibrationDetailFileName")->fontMetrics().elidedText(actualName, Qt::ElideRight, control<QLabel>(page,"calibrationDetailFileName")->contentsRect().width()),
          "a 1368 nm file named 816nm keeps its full name without a misleading wavelength badge");
    page.resize(900, 1000);
    QApplication::processEvents();
    check(scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0,
          "the full-precision CL formula fits the narrow large-font workspace");

    // Both valid documents occupy exactly the same bytes on disk and carry the same mtime.
    auto alternate = QJsonDocument::fromJson(manualBytes).object();
    auto alternateProject = alternate["project"].toObject();
    const auto originalTask = alternateProject["name"].toString();
    const auto alternateTask = QStringLiteral("替换测试");
    alternateProject["name"] = alternateTask;
    alternate["project"] = alternateProject;
    alternate.remove("sha256");
    alternate["sha256"] = QString::fromLatin1(calibrationDigest(alternate));
    const auto alternateBytes = QJsonDocument(alternate).toJson(QJsonDocument::Compact);
    const auto modified = QFileInfo(primary).lastModified();
    const auto replaceSameStamp = [&](const QByteArray& bytes) {
        check(bytes.size() == manualBytes.size(), "equal-length replacement fixture");
        write(primary, bytes);
        QFile file(primary);
        check(file.open(QIODevice::ReadWrite) && file.setFileTime(modified, QFileDevice::FileModificationTime), "restore fixture mtime");
        file.close();
        check(QFileInfo(primary).lastModified() == modified, "mtime matches cached preview");
    };
    replaceSameStamp(alternateBytes);
    refresh->click();
    settle();
    check(control<QLabel>(page, "calibrationMetadataTask")->toolTip() == alternateTask, "refresh bypasses matching path, size and mtime");
    replaceSameStamp(manualBytes);
    control<QPushButton>(page, "calibrationInspectFile")->click();
    settle();
    check(control<QLabel>(page, "calibrationMetadataTask")->toolTip() == originalTask, "inspect bypasses matching path, size and mtime");

    const auto previousSha = rig.service->view().selected.sha256;
    const auto assertChangedFileRejected = [&] {
        check(selectFile->isEnabled(), "apply acts on the completed preview");
        selectFile->click();
        settle();
        const auto view = rig.service->view();
        check(view.error && view.selected.sha256 == previousSha &&
              control<QLabel>(page, "calibrationStatus")->text().contains(QStringLiteral("文件已变化，请刷新")),
              "selection reports changed bytes and keeps the previously loaded calibration");
    };
    write(primary, read(other)); // Another valid calibration with different parameters.
    assertChangedFileRejected();
    const auto formatted = manualBytes + '\n'; // Identical embedded digest, different source bytes.
    write(primary, formatted);
    assertChangedFileRejected();
    refresh->click();
    settle();
    selectFile->click();
    settle();
    const auto selectedSha = QString::fromLatin1(QCryptographicHash::hash(formatted, QCryptographicHash::Sha256).toHex());
    const auto applied = rig.service->view();
    check(!applied.error && applied.selected.filename == primary && applied.selected.sha256 == selectedSha &&
          applied.selected.project.wavelengthNm == 1368 && !applied.companion.valid,
          "applying the inspected 1368 nm replacement removes the same-path 816 nm companion");
    QJsonObject snapshot;
    QString error;
    check(rig.service->prepare(snapshot, &error), qPrintable(error));
    check(snapshot["file_sha256"] == selectedSha && !snapshot.contains("companion_document"),
          "recording locks exactly the newly inspected source bytes");
    auto *activeBadge = control<QLabel>(page, "calibrationCurrentFile");
    write(primary, alternateBytes);
    refresh->click();
    settle();
    selectFile->click();
    settle();
    check(rig.service->view().selected.sha256 == selectedSha && activeBadge->property("tone") == "warning" &&
          !rig.service->view().nextSelectionName.isEmpty(), "locked recording retains its old SHA and replacement warning");
    rig.service->finish();
    settle();
    const auto replacementSha = QString::fromLatin1(QCryptographicHash::hash(alternateBytes, QCryptographicHash::Sha256).toHex());
    check(rig.service->view().selected.sha256 == replacementSha && activeBadge->text() == QStringLiteral(".vcal 已就绪") &&
          activeBadge->property("tone") == "good" && activeBadge->toolTip().contains(alternateTask),
          "finishing recording activates the same-path replacement and clears the old badge warning");
    {
        CalibrationService restarted(rig.root.path());
        restarted.synchronize();
        const auto restored = restarted.view();
        check(restored.selected.valid && restored.selected.filename == primary && restored.selected.sha256 == replacementSha &&
              restored.selected.project.wavelengthNm == 1368 && !restored.companion.valid,
              "a fresh service restores the valid single-channel selection from disk");
    }

    auto corrupt = QJsonDocument::fromJson(manualBytes).object();
    auto project = corrupt["project"].toObject();
    project["manual_formula"] = QStringLiteral("CL = (19R + 1) ppmv·m");
    corrupt["project"] = project;
    corrupt.remove("sha256");
    corrupt["sha256"] = QString::fromLatin1(calibrationDigest(corrupt));
    write(primary, QJsonDocument(corrupt).toJson());
    const auto invalid = CalibrationFileStore(rig.root.path()).read(primary, false, &error);
    check(!invalid.valid && invalid.summary.isEmpty() && error.contains(QStringLiteral("系数不匹配")),
          "a digest-valid file failing semantic validation publishes no summary");
    control<QPushButton>(page, "calibrationRevise")->click();
    settle();
    check(activeBadge->text() == QStringLiteral(".vcal 已失效") && activeBadge->property("tone") == "warning" &&
          activeBadge->toolTip() == error, "creating a revision reports the active file validation failure in the badge");
    write(primary, alternateBytes);
    refresh->click();
    settle();
    check(activeBadge->property("tone") == "good", "restoring the active file clears the revision warning");
    write(primary, QJsonDocument(corrupt).toJson());
    refresh->click();
    settle();
    check(empty->isVisible() && empty->text() == error && !card->isVisible() && !selectFile->isEnabled() &&
          !control<QWidget>(page, "calibrationMetadata")->isVisible() &&
          !control<QFrame>(page, "calibrationStagePillFrame")->isVisible(),
          "semantic error takes precedence over both old active-file parameters and invalid data");
    check(activeBadge->text() == QStringLiteral(".vcal 已失效") && activeBadge->property("tone") == "warning" &&
          activeBadge->toolTip() == error, "active calibration badge reports semantic validation failure");
    const auto lockedTarget = combo->itemData(manualRow).toString();
    combo->setCurrentIndex(manualRow);
    settle();
    QTimer::singleShot(0, [&] {
        auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        check(dialog && dialog->text().contains(QFileInfo(lockedTarget).fileName()), "delete confirmation names its locked target");
        combo->setCurrentIndex(combo->findData(other));
        dialog->button(QMessageBox::Yes)->click();
    });
    control<QPushButton>(page, "calibrationDeleteFile")->click();
    settle();
    check(!QFileInfo::exists(lockedTarget) && QFileInfo::exists(other), "changing the candidate in the modal loop cannot redirect deletion");
    page.close();
}

static double luminance(QColor color)
{
    const auto linear = [](double x){ return x <= 0.04045 ? x/12.92 : std::pow((x+0.055)/1.055,2.4); };
    return 0.2126*linear(color.redF()) + 0.7152*linear(color.greenF()) + 0.0722*linear(color.blueF());
}

static void checkAccentText(const QImage& image)
{
    const QColor accent("#1D5AA3");
    const auto background = image.pixelColor(image.width()/2,4);
    bool found = false;
    for (int y=4; y<image.height()-4 && !found; ++y)
        for (int x=5; x<image.width()-5; ++x) {
            const auto c = image.pixelColor(x,y);
            if (qAbs(c.red()-accent.red())<=3 && qAbs(c.green()-accent.green())<=3 && qAbs(c.blue()-accent.blue())<=3) {
                found = true;
                break;
            }
        }
    check(found && (luminance(background)+0.05)/(luminance(accent)+0.05)>=4.5,
          "rendered light-theme accent text contrasts with the control background by at least 4.5:1");
}

static void pendingFitWorkspace()
{
    Rig rig;
    rig.service->createProject(QStringLiteral("实验室标准定标"), WaterCalibrationUnits::integratedColumn, 816, 10);
    rig.service->synchronize();
    rig.stage(100,2,4);
    rig.stage(200,4,8);
    rig.service->addStage(340,2000,QStringLiteral("重复性复核"));
    rig.service->synchronize();
    rig.pair(6,12);
    rig.service->startStage(2);
    rig.service->synchronize();
    for (int peak : {5,7,5,7}) {
        rig.now += 500;
        rig.pair(peak,12);
    }
    rig.service->confirmReview();
    rig.service->generateManualFile(QStringLiteral("原位参考"),1368,"CL = 2R");
    rig.service->synchronize();

    WaterCalibrationPage page(nullptr,rig.root.path(),rig.service);
    page.resize(1280,900);
    page.show();
    const auto settle = [&] {
        for (int pass=0; pass<3; ++pass) {
            rig.service->synchronize();
            QApplication::processEvents();
        }
    };
    auto *tabs = control<QTabWidget>(page,"calibrationWorkspaces");
    auto *choices = control<QTableWidget>(page,"calibrationStageMetrics");
    auto *results = control<QComboBox>(page,"calibrationFitComparison");
    auto *pending = control<QPushButton>(page,"calibrationPendingRow");
    auto *filename = control<QLineEdit>(page,"calibrationFilename");
    auto *library = control<QListWidget>(page,"calibrationFileList");
    auto *files = control<QComboBox>(page,"calibrationFiles");
    control<QTableWidget>(page,"calibrationStages")->selectRow(2);
    tabs->setCurrentIndex(2);
    settle();
    for (int i = 0; i < choices->rowCount(); ++i) choices->item(i,0)->setCheckState(Qt::Unchecked);
    control<QPushButton>(page,"calibrationFit")->click();
    auto noPeak = cycle(816, 1, rig.cycleId++);
    for (auto& point : noPeak.dliaPoints) point.h1 = 0;
    noPeak.normalizedFeature = FpgaWave::normalizedCycleFeature(noPeak);
    rig.bus.publish(1700000000000000ULL, noPeak);
    settle();
    auto *hint = control<QLabel>(page, "calibrationStatus");
    check(hint->isVisible() && hint->toolTip().contains(QStringLiteral("至少两个")), "fit validation survives refresh in header");
    auto *reading = control<QLabel>(page, "calibrationLive816");
    check(std::isnan(rig.service->view().recentPeaks.value(816)) && reading->text().startsWith(QStringLiteral("R=—")) &&
          !reading->text().contains("nan", Qt::CaseInsensitive), "no-peak cycle displays a dash");
    choices->item(0,0)->setCheckState(Qt::Checked);
    choices->item(1,0)->setCheckState(Qt::Checked);
    control<QPushButton>(page,"calibrationFit")->click();
    settle();
    const auto subset = rig.service->view().project.fits.value(816);
    choices->item(2,0)->setCheckState(Qt::Checked);
    control<QPushButton>(page,"calibrationFit")->click();
    settle();
    results->setCurrentIndex(0);
    tabs->setCurrentIndex(3);
    settle();
    const auto proposed = QStringLiteral("实验室标准定标_") +
        QDateTime::fromString(subset.parameters.createdUtc,Qt::ISODateWithMs).toLocalTime().toString("MMdd-HHmm");
    check(pending->isVisible() && filename->text().isEmpty() && filename->placeholderText()==proposed &&
          control<QLabel>(page,"calibrationFormula")->toolTip()==QStringLiteral("C = 500 × R + 0") &&
          control<QLabel>(page,"calibrationCreatedUtc")->toolTip()==QStringLiteral("生成写盘时确定"),
          "pending preview uses the explicitly browsed subset and stable filename hint");
    check(library->count()==files->count() && library->currentRow()==-1 &&
          control<QFrame>(page,"calibrationStagePillFrame")->findChildren<QLabel *>().size()==3,
          "pending entry stays outside disk indices and displays only the two fitted stage chips");
    for (auto id : {"calibrationSelectFile","calibrationInspectFile","calibrationRevise","calibrationCopyFile","calibrationDeleteFile"}) {
        auto *action = control<QPushButton>(page,id);
        check(!action->isVisible() && !action->isEnabled(),"pending preview isolates all disk actions");
    }
    library->setCurrentRow(0);
    rig.service->refreshFiles();
    settle();
    check(library->currentRow()==0 && !control<QLabel>(page,"calibrationPendingStatus")->isVisible() &&
          control<QPushButton>(page,"calibrationSelectFile")->isEnabled(),"ordinary refresh preserves explicit disk browsing");
    pending->click();
    for (const auto scene : {std::tuple{1280,900,100,false}, {1280,900,100,true}, {900,1000,130,false}, {900,1000,130,true}}) {
        const auto [width,height,scale,dark] = scene;
        page.setFixedSize(width,height);
        page.setTheme(dark,scale);
        const std::array actions{"calibrationStartStage","calibrationConfirmReview","calibrationFit","calibrationGenerate"};
        for (int i=0; i<4; ++i) {
            tabs->setCurrentIndex(i);
            settle();
            auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
            auto *action = control<QPushButton>(page,actions[i]);
            const QRect buttonRect(action->mapTo(scroll->viewport(),QPoint()),action->size());
            const QString geometry = QStringLiteral("tab %1 at %2x%3 scale %4 dark %5 scroll %6/%7")
                .arg(i).arg(width).arg(height).arg(scale).arg(dark)
                .arg(scroll->horizontalScrollBar()->maximum()).arg(scroll->verticalScrollBar()->maximum());
            check(scroll->horizontalScrollBar()->maximum()==0 && scroll->verticalScrollBar()->maximum()==0 &&
                  action->isVisible() && scroll->viewport()->rect().contains(buttonRect),qPrintable(geometry));
            auto *header = control<QWidget>(page, "calibrationCardHeader");
            const auto inHeader = [header](QWidget *widget) {
                return QRect(widget->mapTo(header, QPoint()), widget->size());
            };
            auto *file = control<QLabel>(page, "calibrationCurrentFile");
            auto *compensation = control<QLabel>(page, "calibrationCompensationBadge");
            auto *connection = control<QLabel>(page, "calibrationConnectionBadge");
            auto *reading = control<QLabel>(page, "calibrationLive816");
            auto *second = control<QLabel>(page, "calibrationLive1368");
            check(inHeader(file).right() < inHeader(compensation).left() &&
                  inHeader(compensation).right() < inHeader(connection).left() &&
                  header->rect().contains(inHeader(connection)) && !file->wordWrap() &&
                  inHeader(file).bottom() < inHeader(reading).top() &&
                  inHeader(reading).center().y() == inHeader(second).center().y() &&
                  reading->text().startsWith("R=") && second->text().contains(QStringLiteral("待定标")),
                  "compact header fits three badges above two single-line readings");
            if (width==1280 && !dark && i==0) {
                auto *stages = control<QTableWidget>(page,"calibrationStages");
                check(control<QDoubleSpinBox>(page,"calibrationCellPathM")->suffix().isEmpty() &&
                      control<QDoubleSpinBox>(page,"calibrationStageConcentration")->suffix().isEmpty() &&
                      control<QDoubleSpinBox>(page,"calibrationStageSeconds")->suffix().isEmpty(),"units are outside the numeric fields");
                check(stages->item(2,3)->text()=="2" && stages->item(2,4)->text()=="2" &&
                      control<QLabel>(page,"calibrationProgressText")->text().contains(QStringLiteral("有效 2 / 2 秒")),
                      "configured and effective stage durations and progress display seconds");
                check(stages->horizontalScrollBar()->maximum()==0 && stages->item(2,7)->text()=="19.25%" &&
                      stages->item(2,8)->text()==QStringLiteral("重复性复核") &&
                      stages->horizontalHeaderItem(5)->text()=="816 nm\n周期数",
                      "all nine stage columns keep RSD before the rightmost note column");
            }
            if (width==1280 && !dark && i==2) {
                check(results->height() == 28 && results->count() == 2, "multiple groups retain single-row selector height");
            }
            if (width==1280 && !dark && i==3) {
                auto *browse = control<QPushButton>(page,"calibrationBrowseFile");
                QStyleOptionButton hovered;
                hovered.initFrom(browse);
                hovered.state |= QStyle::State_MouseOver;
                hovered.text = browse->text();
                QImage image(browse->size(),QImage::Format_RGB32);
                image.fill(Qt::white);
                QPainter painter(&image);
                browse->style()->drawControl(QStyle::CE_PushButton,&hovered,&painter,browse);
                painter.end();
                checkAccentText(image);
            }
            if (i==1) {
                auto *stats=control<QFrame>(page,"calibrationStageStatistics");
                check(stats->geometry().right()<action->x() && qAbs(stats->geometry().center().y()-action->geometry().center().y())<=1,
                      "review confirmation shares the statistics row");
            }
        }
    }
    page.setTheme(false,100);
    page.setFixedSize(1280,900);
    auto *generate = control<QPushButton>(page,"calibrationGenerate");
    rig.service->setExternalSessionOpen(true);
    settle();
    check(!generate->isEnabled(),"external recording locks ordinary generation on the open management page");
    rig.service->setExternalSessionOpen(false);
    settle();
    check(generate->isEnabled(),"ordinary generation follows service unlock without a filename edit");
    generate->click();
    check(!generate->isEnabled() && !filename->isEnabled() && !library->isEnabled() &&
          !pending->isEnabled() && !control<QPushButton>(page,"calibrationManualImport")->isEnabled(),
          "generation locks the filename, single submit action, manual entry and library until completion");
    settle();
    QString error;
    const auto path = files->currentData().toString();
    const auto saved = CalibrationFileStore(rig.root.path()).read(path,false,&error);
    check(saved.valid && QFileInfo(path).fileName()=="816nm_"+proposed+".vcal" &&
          saved.project.fits.value(816).stageIds==subset.stageIds &&
          saved.project.fits.value(816).parameters.a==subset.parameters.a &&
          saved.project.fits.value(816).parameters.b==subset.parameters.b && saved.project.stages.size()==3 &&
          library->currentRow()==files->currentIndex() && !pending->isVisible(),
          "empty-name generation selects the saved file with the exact preview stages and coefficients");
    check(filename->isEnabled() && library->isEnabled() && !generate->isEnabled(),
          "completed fitted generation unlocks editing and retires the request");
    tabs->setCurrentIndex(2);
    auto *fit = control<QPushButton>(page,"calibrationFit");
    fit->click();
    settle();
    results->setCurrentIndex(0);
    check(results->currentIndex()==0 && control<QLabel>(page,"calibrationFitState")->text()==QStringLiteral("预览中"),"subset preview selected before refit");
    fit->click();
    settle();
    auto *curves = static_cast<CalibrationFitPlot *>(control<QWidget>(page,"calibrationFitPlot"));
    check(results->currentIndex()==1 && curves->selectedCurve==curves->activeCurve && curves->selectedCurve==1,
          "refitting with all stages realigns the highlighted row and plot even when the active row index is unchanged");
    tabs->setCurrentIndex(3);
    settle();
    check(control<QLabel>(page,"calibrationPendingStatus")->text().endsWith("1 + 2 + 3"),"refit previews all three stages");
    const QStringList requestedNames{"816nm_X.vcal", "?816nm_X", "? 816nm_X", "816nm_ 816nm_X", "_ 816nm__ 816nm_X"};
    for (int n=1; n<=requestedNames.size(); ++n) {
        if (n>1) rig.service->fitProject();
        settle();
        filename->setText(requestedNames[n-1]);
        const auto expected = n==1 ? QStringLiteral("816nm_X.vcal") : QStringLiteral("816nm_X (%1).vcal").arg(n);
        check(pending->accessibleName().endsWith(expected),"preview normalizes wavelength prefixes and collisions");
        control<QPushButton>(page,"calibrationGenerate")->click();
        settle();
        const auto refitted = CalibrationFileStore(rig.root.path()).read(files->currentData().toString(),false,&error);
        check(refitted.valid && refitted.project.fits[816].stageIds.size()==3, "refitted preview writes all three stages");
        check(QFileInfo(files->currentData().toString()).fileName()==expected,"custom filename takes priority and collisions are unique");
    }
    rig.service->fitProject();
    settle();
    check(pending->isVisible(),"refit reopens pending entry");
    const QString previousDisk = files->currentData().toString();
    filename->setText("leave-during-save");
    generate->click();
    tabs->setCurrentIndex(2);
    settle();
    check(files->currentData().toString()==previousDisk && tabs->currentIndex()==2 &&
          QFileInfo::exists(QDir(CalibrationFileStore(rig.root.path()).directory()).filePath("816nm_leave-during-save.vcal")),
          "leaving while writing preserves the disk selection when the request completes");
    rig.service->fitProject();
    tabs->setCurrentIndex(3);
    settle();
    rig.service->addStage(500,2000);
    settle();
    check(!pending->isVisible() && !generate->isEnabled() && library->currentRow()>=0 &&
          filename->placeholderText()==QStringLiteral("新建或复制文件名"),"stage changes retire the pending fit and restore disk details");
}

static void sixStageFitLayout()
{
    Rig rig;
    rig.task();
    const std::array peaks{2, 5, 6, 9, 10, 11};
    for (int i = 0; i < 6; ++i) rig.stage(100 * (i+1), peaks[i], 4);
    rig.service->confirmReview();
    rig.service->synchronize();
    WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
    page.resize(1280, 900);
    page.show();
    auto *tabs = control<QTabWidget>(page, "calibrationWorkspaces");
    tabs->setCurrentIndex(2);
    QApplication::processEvents();
    auto *selector = control<QComboBox>(page, "calibrationFitComparison");
    auto *metrics = control<QTableWidget>(page, "calibrationStageMetrics");
    auto *fit = control<QPushButton>(page, "calibrationFit");
    const int initialHeight = selector->height();
    check(metrics->rowCount() == 6 && !selector->isEnabled(), "six stages are visible before the first fit");
    for (int row = 0; row < 6; ++row)
        check(metrics->item(row,0)->checkState() == Qt::Checked, "empty fit defaults to all stages checked");
    for (int pass = 0; pass < 3; ++pass) {
        if (pass) {
            metrics->item(pass,0)->setCheckState(Qt::Unchecked);
            check(metrics->item(pass,1)->text() == QStringLiteral("参与"), "next selection preserves preview membership");
        }
        fit->click();
        rig.service->synchronize();
        QApplication::processEvents();
        check(selector->height() == initialHeight && selector->currentIndex() == pass, "new fit is previewed without growing selector");
    }
    for (int scale : {100,130}) for (bool dark : {false,true}) {
        page.setFixedSize(scale == 100 ? QSize(1280,900) : QSize(900,1000));
        page.setTheme(dark,scale);
        QApplication::processEvents();
        auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
        check(scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0 &&
              metrics->horizontalScrollBar()->maximum() == 0 && metrics->verticalScrollBar()->maximum() == 0 &&
              metrics->viewport()->rect().contains(metrics->visualItemRect(metrics->item(5,6))),
              "all six rows and seven columns fit without scrolling");
    }
}

static void acquisitionStageColumns()
{
    Rig rig;
    auto project = rig.complete().project;
    project.stages[0].note = QStringLiteral("低浓度标气");
    project.stages[1].note = QStringLiteral("中浓度复测");
    project.stages[2].note = QStringLiteral("高浓度标气，管路稳定后重复采集并核对峰值与阶段重复性");
    project.invalidateFits();
    for (auto wave : {816, 1368}) {
        auto& samples = project.stages[1].samples[wave];
        const double mean = wave == 816 ? 12.34 : 56.78;
        const double rsd = wave == 816 ? 1.23 : 4.56;
        const double delta = mean * rsd / 100 * std::sqrt(3.0 / 4.0);
        for (int i = 0; i < samples.size(); ++i)
            samples[i].feature.peak = mean + (i % 2 ? delta : -delta);
    }
    CalibrationFileStore store(rig.root.path());
    QString error;
    check(store.saveDraft(project, &error), qPrintable(error));
    rig.service->openProject(store.draftPath(project.id), true);
    rig.service->synchronize();
    WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
    page.setFixedSize(1280, 800);
    page.show();
    auto *table = control<QTableWidget>(page, "calibrationStages");
    const QStringList labels{QStringLiteral("阶段"), QStringLiteral("浓度\n(ppmv)"), QStringLiteral("状态"),
        QStringLiteral("目标\n(秒)"), QStringLiteral("有效\n(秒)"), QStringLiteral("816/1368\n周期数"),
        QStringLiteral("峰值\n均值"), QStringLiteral("阶段\nRSD"), QStringLiteral("备注")};
    constexpr std::array widths{36, 68, 52, 58, 58, 80};
    for (int scale : {100, 130}) for (bool dark : {false, true}) {
        page.setTheme(dark, scale);
        QApplication::processEvents();
        auto *header = table->horizontalHeader();
        check(table->columnCount() == labels.size(), "stage table has nine columns");
        auto sectionFont = header->font();
        sectionFont.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(sectionFont);
        for (int col = 0; col < labels.size(); ++col) {
            check(table->horizontalHeaderItem(col)->text() == labels[col], "stage headers follow acquisition order");
            const auto lines = labels[col].split('\n');
            for (const auto& line : lines)
                check(metrics.horizontalAdvance(line) + 7 <= table->columnWidth(col),
                      "each header line fits with both 3 px insets and the 1 px divider");
            check(metrics.lineSpacing() * lines.size() <= header->height(), "all header lines fit vertically");
            if (col < int(widths.size()))
                check(table->columnWidth(col) == qRound(widths[col] * scale / 100.0), "fixed stage column width");
        }
        const int minimum = qRound(96 * scale / 100.0);
        check(table->item(0,7)->text() == "0.00% / 0.00%" &&
              table->item(1,7)->text() == "1.23% / 4.56%" && table->item(1,6)->text() == "12.34 / 56.78",
              "dual-wavelength rows show both means and both RSDs");
        for (int col : {6, 7}) {
            for (int row = 0; row < table->rowCount(); ++row) {
                auto *item = table->item(row, col);
                const int textWidth = table->visualItemRect(item).width() - 6 -
                    2 * (table->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, table) + 1);
                check(table->fontMetrics().elidedText(item->text(), table->textElideMode(), textWidth) == item->text(),
                      "dual-wavelength reading fits inside the delegate and stylesheet margins");
            }
        }
        check(table->horizontalScrollBar()->maximum() == 0 && header->length() == table->viewport()->width() &&
              table->columnWidth(8) >= minimum, "all columns fit and the note fills the remaining width");
        check(table->item(2,8)->toolTip() == project.stages[2].note &&
              table->item(2,8)->text() == project.stages[2].note && table->textElideMode() == Qt::ElideRight,
              "long note retains its full text and tooltip");
        table->setFixedWidth(420);
        QApplication::processEvents();
        check(table->columnWidth(8) == minimum && table->horizontalScrollBar()->maximum() > 0,
              "narrow table scrolls with the note at its scaled minimum width");
        table->setMinimumWidth(0);
        table->setMaximumWidth(QWIDGETSIZE_MAX);
        QApplication::processEvents();
    }
}

int main(int argc,char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    if(app.arguments().value(1)=="--dpi-check") {
        std::cout<<"Qt primary screen DPI scale="<<app.primaryScreen()->devicePixelRatio()<<std::endl;
        check(std::abs(app.primaryScreen()->devicePixelRatio()-app.arguments().value(2).toDouble())<0.01,"Qt renders at the requested process DPI scale");
    }
    qreal previousAxisLeft = 0;
    for (int scale : {100, 130}) {
        CalibrationFitPlot fit;
        fit.setFont(PlotAxisChecks::scaledFont(fit, scale));
        fit.resize(640, 340);
        fit.deviations = {0, 0};
        qreal left = 0;
        QStringList previousX, previousY;
        for (const auto& [low, high] : PlotAxisChecks::ranges) {
            fit.points = {{low, low}, {high, high}};
            PlotAxisChecks::verify(&fit, left, fit.font(), fit.fontMetrics().height() + 18);
            const auto x = fit.property("xAxisTickLabels").toStringList();
            const auto y = fit.property("yAxisTickLabels").toStringList();
            check(x.size() >= 2 && x != previousX && y != previousY,
                  "direct fit point replacement redraws both axis ranges");
            previousX = x;
            previousY = y;
        }
        PlotAxisChecks::checkScale(previousAxisLeft, left);
        fprintf(stderr, "fit axis %d %g\n", scale, left);
    }
    acquisitionStageColumns();
    sixStageFitLayout();
    restoredReviewSelection();
    restoredStageEditors();
    {
        Rig rig;
        const auto source = rig.complete().project;
        const auto legacyFit = [&](int wave) {
            auto dataset = Dataset::create(source.name, wave, channelForWavelength(wave), "ppmv");
            for (const auto& stage : source.stages) {
                Sample sample;
                sample.feature = stage.samples.value(wave).first().feature;
                sample.concentration = stage.concentration;
                dataset.samples.append(sample);
            }
            const auto result = FitModel::create("linear",1)->fit(dataset);
            check(result.success, qPrintable(result.error));
            return result.fit;
        };
        QString error;
        const auto imported = CalibrationProject::importLegacy(legacyFit(816), legacyFit(1368), &error);
        CalibrationFileStore store(rig.root.path());
        check(error.isEmpty() && store.saveDraft(imported, &error), qPrintable(error));
        rig.service->openProject(store.draftPath(imported.id), true);
        rig.service->synchronize();
        WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
        page.show();
        control<QTabWidget>(page,"calibrationWorkspaces")->setCurrentIndex(2);
        QApplication::processEvents();
        auto *warning = control<QLabel>(page,"calibrationFitWarning");
        check(control<QLabel>(page,"calibrationFitMetricsContext")->text().contains(QStringLiteral("最大阶段误差 —")) &&
              warning->isVisible() && !warning->text().isEmpty() && warning->toolTip().contains(QStringLiteral("缺失的原始阶段")),
              "stage-free legacy import shows unavailable error and the original fit warning");
    }
    pendingFitWorkspace();
    fitGridGeometry();
    fileWorkspace();
    {
        Rig rig;
        WaterCalibrationPage page(nullptr, rig.root.path(), rig.service);
        page.resize(1280, 900);
        page.show();
        auto *tabs = control<QTabWidget>(page, "calibrationWorkspaces");
        tabs->setCurrentIndex(3);
        rig.task();
        rig.service->addStage(100);
        rig.service->synchronize();
        QApplication::processEvents();
        rig.service->generateManualFile(QStringLiteral("手动定标"), 1368, "CL = (2R + 1) ppmv·m");
        rig.service->synchronize();
        QApplication::processEvents();
        const auto original = rig.service->view().files.value(0);
        const auto originalBytes = read(original);
        auto *manual = control<QPushButton>(page, "calibrationManualImport");
        auto *generate = control<QPushButton>(page, "calibrationGenerate");
        auto *filename = control<QLineEdit>(page, "calibrationFilename");
        auto *stack = control<QStackedWidget>(page, "calibrationFilePages");
        auto *slope = control<QLineEdit>(page, "manualCalibrationSlope");
        auto *intercept = control<QLineEdit>(page, "manualCalibrationIntercept");
        auto *remote = control<QPushButton>(page, "manualCalibrationWave816");
        auto *local = control<QPushButton>(page, "manualCalibrationWave1368");
        filename->setText("ordinary");
        manual->click();
        check(stack->currentIndex() == 1 && manual->isChecked() && !generate->isEnabled(), "inline manual mode starts without a channel or coefficients");
        filename->setText("discard");
        control<QPushButton>(page, "manualCalibrationCancel")->click();
        check(stack->currentIndex() == 0 && filename->text() == "ordinary" && !generate->isEnabled(), "cancel restores the ordinary filename and keeps generation disabled without a fit");
        manual->click();
        manual->click();
        check(stack->currentIndex() == 0 && filename->text() == "ordinary", "toggling import exits manual mode");
        manual->click();
        filename->setText(QStringLiteral("手动定标"));
        slope->setText("6895");
        intercept->setText("-1364");
        check(!generate->isEnabled(), "valid coefficients require explicit wavelength");
        remote->click();
        local->click();
        slope->setText("bad");
        check(!remote->isChecked() && !generate->isEnabled(), "wavelengths are exclusive and invalid coefficients disable generation");
        const auto txt = rig.root.filePath("formula.txt");
        const auto bytes = QStringLiteral("CL = (6895.00000000000000001R − 1364) ppmv·m").toUtf8().leftJustified(4096, ' ');
        const auto loadText = [&](const QByteArray& contents) {
            write(txt, contents);
            QTimer::singleShot(0, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                check(dialog, "coefficient import opens the text file picker");
                dialog->selectFile(txt);
                QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
                if (contents.size() > 4096) QTimer::singleShot(150, [] {
                    auto *warning = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                    check(warning && warning->text().contains("4096"), "oversize formula shows the size limit");
                    warning->accept();
                });
            });
            control<QPushButton>(page, "manualCalibrationLoad")->click();
        };
        loadText(bytes);
        check(slope->text() == "6895.00000000000000001" && intercept->text() == "-1364",
              "4096-byte UTF-8 import preserves coefficient digits");
        slope->setText("42");
        loadText(bytes + ' ');
        check(slope->text() == "42", "4097-byte import preserves the user's input");
        slope->setText("6895");
        filename->clear();
        check(!generate->isEnabled(), "empty manual filename disables generation");
        filename->setText(QStringLiteral("手动定标"));
        auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
        for (int scene = 0; scene < 3; ++scene) {
            const bool narrow = scene == 2;
            page.resize(narrow ? 900 : 1280, narrow ? 1000 : 900);
            page.setTheme(scene == 1, narrow ? 130 : 100);
            QApplication::processEvents();
            check(remote->y() == local->y() && remote->width() >= remote->sizeHint().width() &&
                  local->width() >= local->sizeHint().width() && stack->currentWidget()->rect().contains(local->geometry()),
                  "both optical path pills fit on a single row without clipping");
            check(scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0,
                  "inline manual workspace has zero outer scrolling");
            check(control<QLabel>(page, "manualCalibrationFormula")->text() == QStringLiteral("CL = (6895R − 1364) ppmv·m") &&
                  control<QLabel>(page, "manualCalibrationCheck")->text().contains("5531") &&
                  control<QLabel>(page, "manualCalibrationHeading")->text().contains(QStringLiteral("1368nm_手动定标 (2).vcal")),
                  "live formula, check point and proposed filename follow the shared controls");
        }
        page.setTheme(false, 100);
        page.resize(1280, 900);
        QApplication::processEvents();
        check(generate->isEnabled(), "valid inline manual formula can be generated");
        const auto lockedInputs = [&] {
            return !generate->isEnabled() && !filename->isEnabled() && !slope->isEnabled() && !intercept->isEnabled() &&
                   !local->isEnabled() && !remote->isEnabled() && !control<QPushButton>(page, "manualCalibrationLoad")->isEnabled();
        };
        {
            QLockFile writer(QFileInfo(original).dir().filePath(".write.lock"));
            check(writer.tryLock(0), "hold the real calibration writer lock");
            generate->click();
            check(lockedInputs(), "all manual inputs and submit lock immediately");
            generate->click();
            rig.service->synchronize();
            QApplication::processEvents();
            check(stack->currentIndex() == 1 && generate->isEnabled() && filename->isEnabled() && remote->isEnabled() &&
                  local->isEnabled() && slope->isEnabled() && intercept->isEnabled() && control<QPushButton>(page, "manualCalibrationLoad")->isEnabled() &&
                  filename->text() == QStringLiteral("手动定标") && slope->text() == "6895" && intercept->text() == "-1364" &&
                  control<QLabel>(page, "calibrationStatus")->text().contains(QStringLiteral("正在写")), "failed generation unlocks and preserves inputs with a visible error");
        }
        generate->click();
        rig.service->synchronize();
        const auto files = rig.service->view().files;
        auto generated = files;
        generated.removeAll(original);
        check(generated.size() == 1 && QFileInfo(generated.first()).fileName() == QStringLiteral("1368nm_手动定标 (2).vcal") &&
              read(original) == originalBytes, "manual import creates a uniquely named file without overwriting the original");
        QApplication::processEvents();
        rig.service->synchronize(); // The new candidate now has its own inspection.
        for (int i = 0; i < 4; ++i) QApplication::processEvents();
        check(control<QComboBox>(page, "calibrationFiles")->currentData().toString() == generated.first() &&
              control<QLabel>(page, "calibrationFormula")->text() == QStringLiteral("CL = (6895R − 1364) ppmv·m"),
              "visible file manager shows the newly generated file and formula");
        check(stack->currentIndex() == 0 && !manual->isChecked() && filename->text() == "ordinary", "successful generation restores the ordinary workspace");
        manual->click();
        auto *list = control<QListWidget>(page, "calibrationFileList");
        const auto pos = list->visualItemRect(list->currentItem()).center();
        for (auto eventType : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(eventType, QPointF(pos), list->viewport()->mapToGlobal(pos), Qt::LeftButton,
                              eventType == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(list->viewport(), &event);
        }
        check(stack->currentIndex() == 0 && !manual->isChecked(), "clicking even the already selected file exits manual mode");
        auto *stages = control<QTableWidget>(page, "calibrationStages");
        check(stages->rowCount() == 0, "file generation does not rebuild hidden stage tables");
        for (int leave = 0; leave < 4; ++leave) {
            manual->click();
            filename->setText("manual draft");
            if (leave == 0) { tabs->setCurrentIndex(2); tabs->setCurrentIndex(3); }
            if (leave == 1) {
                control<QPushButton>(page, "calibrationSectionButton2")->click();
                control<QPushButton>(page, "calibrationSectionButton1")->click();
            }
            if (leave == 2) { page.hide(); page.show(); }
            if (leave == 3) control<QPushButton>(page, "calibrationRefreshFiles")->click();
            check(!manual->isChecked() && stack->currentIndex() == 0 && filename->text() == "ordinary" &&
                  filename->isEnabled() && !generate->isEnabled(), "navigation, hide and refresh restore ordinary controls without an eligible fit");
        }
        manual->click();
        filename->setText("leave-before-completion");
        local->click();
        slope->setText("1");
        intercept->setText("2");
        generate->click();
        check(lockedInputs(), "generation pending before switching away");
        tabs->setCurrentIndex(2);
        tabs->setCurrentIndex(3);
        manual->click();
        filename->setText("new input");
        rig.service->synchronize();
        QApplication::processEvents();
        check(stack->currentIndex() == 1 && filename->text() == "new input" && filename->isEnabled() &&
              control<QComboBox>(page, "calibrationFiles")->currentData().toString() == generated.first(),
              "a completed abandoned generation cannot overwrite a new edit or select its result");
        manual->click();
        tabs->setCurrentIndex(0);
        check(stages->rowCount() == 1, "returning to acquisition shows the current stages");
        QString error;
        const auto file = CalibrationFileStore(rig.root.path()).read(generated.first(), false, &error);
        const auto fit = file.project.fits.value(1368).parameters;
        check(file.valid && fit.a == 6895 && fit.b == -1364 && file.project.manualFormula == QStringLiteral("CL = (6895R − 1364) ppmv·m"),
              "numeric entries generate the signed formula with its integrated concentration unit");
    }
    {
        Rig compare;
        compare.task(816, QStringLiteral("ppmv·m"), 10);
        compare.stage(100,2,4);
        compare.bus.setDevice(true, "fpga_virtual_tcp"); compare.service->synchronize();
        compare.stage(200,4,4);
        compare.service->addStage(340, 2000); compare.service->synchronize();
        compare.pair(6, 4);
        WaterCalibrationPage review(nullptr,compare.root.path(),compare.service);
        review.resize(1280, 900); review.show();
        compare.service->startStage(2); compare.service->synchronize();
        QApplication::processEvents();
        for (int peak : {5, 7, 5, 7}) {
            compare.now += 500;
            compare.pair(peak, 4);
        }
        control<QTabWidget>(review,"calibrationWorkspaces")->setCurrentIndex(2); QApplication::processEvents();
        auto *choices = control<QTableWidget>(review,"calibrationStageMetrics");
        auto *results = control<QComboBox>(review,"calibrationFitComparison");
        auto *metrics = control<QTableWidget>(review,"calibrationStageMetrics");
        auto *context = control<QLabel>(review,"calibrationFitState");
        check(!results->isEnabled() && metrics->rowCount() == 3, "live acquisition populates three rows before fitting");
        const auto acquired = compare.service->view().project;
        for (int row = 0; row < metrics->rowCount(); ++row) {
            const auto& stage = acquired.stages[row];
            for (int col : {1, 3, 4, 5})
                check(metrics->item(row,col) && metrics->item(row,col)->text() == QStringLiteral("—"), "unfitted metrics show placeholders");
            check(metrics->item(row,2) && metrics->item(row,2)->text().toDouble() == acquired.referenceConcentration(816, stage) &&
                  metrics->item(row,6) && metrics->item(row,6)->text() == QString::number(stage.statistics(816).used),
                  "each completed stage immediately shows its reference and effective cycle count");
        }
        auto *progress = control<QProgressBar>(review,"calibrationFitProgress");
        check(choices->rowCount()==3,"completed stages are independently selectable");
        const auto fit = [&]{ control<QPushButton>(review,"calibrationFit")->click(); compare.service->synchronize(); QApplication::processEvents(); };
        choices->item(2,0)->setCheckState(Qt::Unchecked); fit();
        auto *tabs = control<QTabWidget>(review,"calibrationWorkspaces");
        tabs->setCurrentIndex(3);
        auto *generate = control<QPushButton>(review,"calibrationGenerate");
        const auto generateAndSettle = [&] {
            generate->click();
            for (int pass=0; pass<3; ++pass) { compare.service->synchronize(); QApplication::processEvents(); }
        };
        generateAndSettle();
        check(compare.service->view().files.size()==1 && !generate->isEnabled(),"saving the sole group retires its preview");
        tabs->setCurrentIndex(2);
        check(results->count()==1 && results->currentIndex()==0,"sole saved group remains selected");
        results->activated(0);
        tabs->setCurrentIndex(3);
        check(control<QPushButton>(review,"calibrationPendingRow")->isVisible() && generate->isEnabled(),"reactivating the same group restores the pending preview");
        generateAndSettle();
        check(compare.service->view().files.size()==2,"reactivated group writes a second file");
        tabs->setCurrentIndex(2);
        choices->item(2,0)->setCheckState(Qt::Checked); fit();
        check(results->count()==2 && results->itemText(1).contains(QStringLiteral("★已采用")) && progress->value()==progress->maximum(),
              "two groups retain distinct comparison rows, the adopted marker and completed progress");
        check(metrics->isVisible() && metrics->rowCount() == 3 &&
              metrics->item(2,1)->text() == QStringLiteral("参与") && context->text().contains(QStringLiteral("已采用")),
              "default stage metrics belong to the adopted curve");
        const double adoptedPrediction = metrics->item(2,3)->text().toDouble();
        auto *graph = control<QWidget>(review,"calibrationFitPlot");
        const auto image = graph->grab().toImage();
        for (int i=0; i<2; ++i) {
            const auto color = CalibrationFitPlot::lineColor(i).toRgb();
            int pixels = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x)
                if (image.pixelColor(x,y).rgb() == color.rgb()) ++pixels;
            check(pixels > 10, "each comparison curve is visible in the same plot");
        }
        control<QPushButton>(review,"calibrationPreviousFit")->click();
        control<QPushButton>(review,"calibrationNextFit")->click();
        check(results->currentIndex() == 1, "right arrow previews the next group");
        control<QPushButton>(review,"calibrationPreviousFit")->click();
        const auto *preview = static_cast<CalibrationFitPlot*>(graph);
        check(preview->selectedCurve == 0 && preview->activeCurve == 1,
              "previewing a candidate preserves the adopted curve until applied");
        const auto project = compare.service->view().project;
        const auto& cycles = project.stages[2].samples[816];
        double predictedSum = 0, squaredErrors = 0;
        for (const auto& cycle : cycles) {
            const double predicted = 500 * cycle.feature.peak;
            predictedSum += predicted;
            squaredErrors += std::pow(3400 - predicted, 2);
        }
        const double predicted = predictedSum / cycles.size();
        const double rmse = std::sqrt(squaredErrors / cycles.size());
        check(metrics->item(2,0)->text() == QStringLiteral("阶段 3") && metrics->item(2,1)->text() == QStringLiteral("未参") &&
              metrics->item(2,2)->text().toDouble() == 3400 && metrics->item(2,3)->text().toDouble() == predicted &&
              metrics->item(2,4)->text().toDouble() == 3400 - predicted &&
              std::abs(metrics->item(2,5)->text().toDouble() - rmse) < 0.001 &&
              metrics->item(2,6)->text().toInt() == cycles.size() && adoptedPrediction != predicted &&
              context->text().contains(QStringLiteral("预览中")),
              "held-out stage shows its reference, prediction, signed residual and per-cycle RMSE in output units");
        for (int scale : {100, 130}) for (int width : {900, 1280}) {
            review.setTheme(false, scale); review.resize(width, 1000); QApplication::processEvents();
            const auto viewport = control<QTabWidget>(review,"calibrationWorkspaces")->currentWidget();
            const QRect metricsRect(metrics->mapTo(viewport, QPoint()), metrics->size());
            check(viewport->rect().contains(metricsRect) && metrics->viewport()->height() >= metrics->rowHeight(0),
                  "stage metrics fit the workspace and at least one data row is visible");
        }
        review.setTheme(false, 100);
        control<QPushButton>(review,"calibrationApplyFit")->click();
        compare.service->synchronize(); QApplication::processEvents();
        const auto priorFiles = compare.service->view().files;
        compare.service->generateFile("subset"); compare.service->synchronize();
        QString error; auto files=compare.service->view().files;
        for (const auto& path : priorFiles) files.removeAll(path);
        check(files.size()==1,"selected subset generates a calibration file");
        auto saved=CalibrationFileStore(compare.root.path()).read(files.first(),false,&error);
        check(saved.valid && saved.project.stages.size()==3 && saved.project.fits[816].stageIds.size()==2,
              "reopening recomputes the chosen group and preserves the unused stage");
        auto *stages=control<QTableWidget>(review,"calibrationStages");
        check(stages->item(0,6)->text()=="2" && stages->item(0,7)->text()=="0.00%", "stage rows show full-stage mean and RSD");
    }
    {
        Rig rig;
        rig.task(); rig.stage(100,2,4);
        const auto first = rig.service->view();
        const auto legacy = QDir(QFileInfo(first.drafts.first()).absolutePath()).filePath("task_" + first.project.id + ".vcaldraft");
        check(QFile::rename(first.drafts.first(), legacy), "legacy UUID-named draft fixture");
        // Carry its increment files alongside the checkpoint as in an existing installation.
        if (QFileInfo::exists(first.drafts.first() + ".parts"))
            check(QDir().rename(first.drafts.first() + ".parts", legacy + ".parts"), "move fixture progress");
        rig.task(); rig.stage(200,4,8); rig.service->addStage(300,1000); rig.service->synchronize();
        const auto bytes = read(legacy);
        WaterCalibrationPage review(nullptr,rig.root.path(),rig.service); review.show();
        control<QTabWidget>(review,"calibrationWorkspaces")->setCurrentIndex(2); QApplication::processEvents();
        const auto* drafts = control<QComboBox>(review,"calibrationDrafts");
        const auto timestamp = QDateTime::fromString(first.project.createdUtc, Qt::ISODateWithMs).toLocalTime().toString("yyyy-MM-dd HH:mm:ss.zzz");
        check(drafts->itemText(drafts->findData(legacy)).contains(timestamp), "old UUID file displays original project creation time");
        auto *combine = control<QPushButton>(review,"calibrationCombineDrafts");
        const auto originalPalette = app.palette();
        for (bool dark : {true, false}) {
            app.setPalette(VaporView::appThemePalette(dark));
            review.setTheme(dark, 100);
            QTimer::singleShot(0, [&]{
                auto* dialog = QApplication::activeModalWidget();
                check(dialog && dialog->windowFlags().testFlag(Qt::FramelessWindowHint), "joint draft uses custom window frame");
                check(control<QLabel>(*dialog, "customTitleLabel")->text() == dialog->windowTitle(), "joint draft title is visible");
                auto* list = control<QListWidget>(*dialog, "calibrationSourceDrafts");
                const auto body = control<QWidget>(*dialog, "customTitleBarContent")->grab().toImage();
                const auto rows = list->viewport()->grab().toImage();
                check(body.pixelColor(2, body.height()/2) == VaporView::appThemeColor(VaporView::AppThemeColor::Surface, dark),
                      "joint draft body renders with the theme surface");
                check((rows.pixelColor(rows.width()/2, rows.height()-3).lightness() < 128) == dark,
                      "joint draft list follows the active theme");
                control<QToolButton>(*dialog, "windowCloseButton")->click();
            });
            combine->click();
        }
        app.setPalette(originalPalette);
        QTimer::singleShot(0, [&]{
            auto* dialog = QApplication::activeModalWidget(); check(dialog, "cross-draft chooser opens");
            auto* list = control<QListWidget>(*dialog, "calibrationSourceDrafts");
            check(list->count() == 2, "two input drafts available");
            for (int i=0; i<list->count(); ++i) list->item(i)->setCheckState(Qt::Checked);
            dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
        auto *recover = control<QPushButton>(review,"calibrationRecoverDraft");
        auto *busy = control<QProgressBar>(review,"calibrationDraftProgress");
        auto *feedback = control<QLabel>(review,"calibrationStatus");
        combine->click();
        check(busy->isVisible() && !combine->isEnabled() && !recover->isEnabled(), "joint request immediately acknowledges click");
        rig.service->synchronize(); QApplication::processEvents();
        check(!busy->isVisible() && combine->isEnabled() && feedback->toolTip().contains(QStringLiteral("联合草稿已保存")), "joint completion visible");
        const auto merged = rig.service->view();
        check(!merged.error && merged.drafts.size()==3 && merged.project.stages.size()==2 && read(legacy)==bytes,
              "joint draft copies completed stages with source files intact");
        auto *choices = control<QTableWidget>(review,"calibrationStageMetrics");
        check(choices->rowCount()==2 && choices->item(0,0)->toolTip().contains(".vcaldraft"), "joint stages show source draft");
        control<QPushButton>(review,"calibrationFit")->click(); rig.service->synchronize();
        rig.service->generateFile("joint"); rig.service->synchronize(); QString error;
        const auto outputs=rig.service->view().files; check(outputs.size()==1,"joint fit generates one calibration file");
        const auto saved=CalibrationFileStore(rig.root.path()).read(outputs.first(),false,&error);
        check(saved.valid && saved.project.fits[816].parameters.a==50 && saved.project.stages.first().sourceDraft!=saved.project.stages.last().sourceDraft,
              "joint fit coefficients and provenance survive full file validation");
        rig.service->combineDrafts(merged.drafts); rig.service->synchronize();
        check(rig.service->view().error && rig.service->view().project.id==merged.project.id && rig.service->view().drafts.size()==3,
              "overlapping sources cannot count an acquisition twice");
        control<QTabWidget>(review,"calibrationWorkspaces")->setCurrentIndex(0);
        auto *picker = control<QComboBox>(review,"calibrationDrafts");
        picker->setCurrentIndex(picker->findData(legacy));
        recover->click();
        check(busy->isVisible() && !recover->isEnabled(), "restore immediately acknowledges click");
        rig.service->synchronize(); QApplication::processEvents();
        check(!busy->isVisible() && recover->isEnabled() && feedback->toolTip().contains(QFileInfo(legacy).fileName()) &&
              rig.service->view().project.id == first.project.id, "restore reports loaded draft");
        check(QFile::remove(legacy), "remove isolated checkpoint to exercise read failure");
        recover->click(); rig.service->synchronize(); QApplication::processEvents();
        check(!busy->isVisible() && recover->isEnabled() && feedback->toolTip().contains(QStringLiteral("操作失败")) &&
              feedback->toolTip().contains(QFileInfo(legacy).fileName()), "restore error clears busy state and displays reason");
    }
    Rig r;WaterCalibrationPage page(nullptr,r.root.path(),r.service);page.resize(1280,1000);page.show();
    auto *title = control<QFrame>(page, "calibrationSectionNavigation");
    check(!page.findChild<QLabel*>("sectionTitleLabel"), "module switch replaces duplicate title");
    auto *header = control<QWidget>(page, "calibrationCardHeader");
    auto *stepPath = control<QWidget>(page, "calibrationStepPath");
    const std::array<QToolButton*, 6> steps{
        control<QToolButton>(page, "calibrationStep1"), control<QToolButton>(page, "calibrationStep2"),
        control<QToolButton>(page, "calibrationStep3"), control<QToolButton>(page, "calibrationStep4"),
        control<QToolButton>(page, "calibrationStep5"), control<QToolButton>(page, "calibrationStep6")};
    const auto stepImage = [](QToolButton *step) {
        return step->icon().pixmap(step->iconSize(), step->devicePixelRatioF()).toImage();
    };
    const auto checkSteps = [&](const std::array<bool, 6>& expected) {
        QApplication::processEvents();
        for (size_t i = 0; i < steps.size(); ++i) {
            auto *step = steps[i];
            check(step->property("completed").isValid() && step->property("completed").toBool() == expected[i],
                  "header step follows actual calibration state");
            check(!step->icon().isNull() && step->toolTip().contains(expected[i] ? QStringLiteral("已完成") : QStringLiteral("未完成")),
                  "step shows an icon and the correct tooltip state");
        }
    };
    checkSteps({false, false, false, false, false, false});
    const auto incompleteIcon = stepImage(steps[0]);
    const std::array<QString, 6> expectedInstructions{QStringLiteral("创建新任务"), QStringLiteral("已知浓度"),
        QStringLiteral("气路和信号稳定"), QStringLiteral("确认审核完成"),
        QStringLiteral("阶段均值等权"), QStringLiteral("生成 .vcal")};
    for (size_t i = 0; i < steps.size(); ++i)
        check(steps[i]->toolTip().contains(expectedInstructions[i]), "each node carries its own detailed instructions");
    auto *tabs=control<QTabWidget>(page,"calibrationWorkspaces");auto *navigation=control<QFrame>(page,"calibrationNavigationBar");
    checkDarkSurfaces(page, tabs);
    for (auto *track : {navigation, control<QFrame>(page, "calibrationSectionNavigation")}) {
        auto *thumb = track->findChild<QFrame *>(track->objectName() + "SelectionThumb");
        auto *motion = track->findChild<QVariantAnimation *>(track->objectName() + "SelectionAnimation");
        check(thumb && thumb->isVisible() && motion, "both calibration navigation levels show their selection thumb");
        if (motion->state() == QAbstractAnimation::Running) motion->setCurrentTime(motion->duration());
        for (auto *button : track->findChildren<QPushButton *>()) {
            check(track->rect().contains(button->geometry()) && button->width() >= button->fontMetrics().horizontalAdvance(button->text()),
                  "calibration navigation labels fit their segments");
            if (button->isChecked()) check(thumb->geometry() == button->geometry(), "calibration selection is aligned");
        }
    }
    auto *workspaceCard=control<QFrame>(page,"calibrationWorkspaceCard");
    for(int i=0;i<tabs->count();++i) {
        auto *selector=control<QPushButton>(page,qPrintable(QStringLiteral("calibrationPageSelectorButton%1").arg(i+1)));
        selector->click();QApplication::processEvents();
        check(tabs->currentIndex()==i&&selector->isChecked()&&tabs->currentWidget()->isVisible(),"navigation selects its corresponding workspace");
    }
    auto *waterSelector = control<QPushButton>(page,"calibrationSectionButton1");
    auto *compensationSelector = control<QPushButton>(page,"calibrationSectionButton2");
    compensationSelector->click();
    QApplication::processEvents();
    check(compensationSelector->text() == QStringLiteral("温压补偿") && compensationSelector->isChecked() &&
          !tabs->isVisible() && !steps[0]->isVisible(), "compensation switches away from the water-calibration workspace");
    auto *example = control<QCheckBox>(page,"calibrationCompensationExample");
    auto *compensated816 = control<QLabel>(page,"calibrationCompensated816");
    auto *compensated1368 = control<QLabel>(page,"calibrationCompensated1368");
    check(compensated816->text() == QStringLiteral("—"), "no compensation without live data or explicitly enabled example");
    example->click();
    check(compensated816->text() == QStringLiteral("100 ppmv·m") && compensated1368->text() == QStringLiteral("120 ppmv·m"),
          "both example channels apply the configured unity compensation");
    example->click();
    check(compensated816->text() == QStringLiteral("—"), "disabling example cannot substitute its values into live mode");
    waterSelector->click();
    tabs->setCurrentIndex(0);QApplication::processEvents();
    check(waterSelector->isChecked() && steps[0]->isVisible(), "returning to water calibration restores the step path");
    check(control<QPushButton>(page,"calibrationPageSelectorButton1")->isChecked(),"programmatic tab changes update navigation selection");
    check(navigation->geometry().bottom()<workspaceCard->geometry().top(),"navigation sits above the workspace card");
    auto *name=control<QLineEdit>(page,"calibrationTaskName");auto *unit=control<QLabel>(page,"calibrationUnit");
    auto *create=control<QPushButton>(page,"calibrationCreateTask");auto *viewport=name->parentWidget()->parentWidget();
    for(int scale:{100,130})for(int width:{900,1280}) {
        page.setTheme(false,scale);page.resize(width,1000);QApplication::processEvents();
        const QRect nameRect(name->mapTo(&page,QPoint()),name->size());const QRect unitRect(unit->mapTo(&page,QPoint()),unit->size());
        const QRect createRect(create->mapTo(&page,QPoint()),create->size());const QRect viewportRect(viewport->mapTo(&page,QPoint()),viewport->size());
        check(nameRect.center().y()==unitRect.center().y()&&unitRect.center().y()==createRect.center().y(),"task controls share one row");
        check(nameRect.right()<unitRect.left()&&unitRect.right()<createRect.left(),"task controls are ordered without overlap");
        check(viewportRect.contains(nameRect)&&viewportRect.contains(unitRect)&&viewportRect.contains(createRect),"task controls fit the visible workspace");
        for (QWidget *field : {static_cast<QWidget *>(control<QComboBox>(page,"calibrationTaskWave")),
                               static_cast<QWidget *>(control<QDoubleSpinBox>(page,"calibrationCellPathM"))}) {
            const QRect fieldRect(field->mapTo(&page,QPoint()),field->size());
            check(qAbs(fieldRect.center().y() - nameRect.center().y()) <= 1 && viewportRect.contains(fieldRect),
                  "wavelength and optical path fields fit the visible workspace");
        }
        const QRect pathRect(stepPath->mapTo(header, QPoint()), stepPath->size());
        const QRect titleRect(title->mapTo(header, QPoint()), title->size());
        check(header->rect().contains(pathRect) && header->height() <= qRound(80 * scale / 100.0) && pathRect.left() > titleRect.right() &&
                  qAbs(pathRect.center().y() - titleRect.center().y()) <= 1,
              "step path sits directly after the module switch at both sizes and scales");
        const auto firstCenter = steps.front()->geometry().center();
        const auto lastCenter = steps.back()->geometry().center();
        check(lastCenter.x() - firstCenter.x() <= 155 * scale / 100 && lastCenter.y() == firstCenter.y(),
              "path has six evenly aligned, compact nodes");
        auto *node = steps.front();
        node->clearFocus();
        const auto bg = [&](bool hovered) {
            node->setAttribute(Qt::WA_UnderMouse, hovered);
            const auto image = node->grab().toImage();
            return image.pixelColor(image.width() / 2, image.height() / 5);
        };
        check(node->width() == qRound(24 * scale / 100.0) &&
                  node->iconSize().width() == qRound(16 * scale / 100.0),
              "node uses compact header proportions");
        const auto stroke = stepImage(node);
        bool hasPrimaryStroke = false;
        for (int y = 0; y < stroke.height(); ++y)
            for (int x = 0; x < stroke.width(); ++x)
                hasPrimaryStroke |= stroke.pixelColor(x, y) == VaporView::appThemeColor(VaporView::AppThemeColor::Primary, false);
        check(hasPrimaryStroke, "step indicator uses the primary action color");
        check(bg(false) == VaporView::appThemeColor(VaporView::AppThemeColor::HomeDeviceDangerBackground, false) &&
                  bg(true) == VaporView::appThemeColor(VaporView::AppThemeColor::TitleBarHover, false),
              "pending button renders a red background and the home action hover color");
        node->setAttribute(Qt::WA_UnderMouse, false);
    }
    page.setTheme(true, 100);
    QApplication::processEvents();
    const auto track = stepPath->grab().toImage();
    check(track.pixelColor(track.width() / 2, 1) == VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceRaised, true),
          "dark step path paints the card background between nodes");
    page.setTheme(false,100);page.resize(1280,1000);QApplication::processEvents();
    control<QDoubleSpinBox>(page,"calibrationCellPathM")->setValue(25);
    auto *taskWave=control<QComboBox>(page,"calibrationTaskWave");
    taskWave->setCurrentIndex(taskWave->findData(1368));
    check(unit->text()==QStringLiteral("ppmv·m"),"1368 uses the integrated unit");
    taskWave->setCurrentIndex(taskWave->findData(816));
    check(unit->text() == QStringLiteral("ppmv·m"), "new tasks default to path-integrated column calibration");
    control<QLineEdit>(page,"calibrationTaskName")->setText(QStringLiteral("软件测试独立任务"));
    control<QPushButton>(page,"calibrationCreateTask")->click();r.service->synchronize();QApplication::processEvents();
    checkSteps({true, false, false, false, false, false});
    check(stepImage(steps[0]) != incompleteIcon, "creating a task completes only the first indicator");
    steps.front()->setAttribute(Qt::WA_UnderMouse, false);
    const auto completeButton = steps.front()->grab().toImage();
    check(completeButton.pixelColor(completeButton.width() / 2, completeButton.height() / 5) ==
              VaporView::appThemeColor(VaporView::AppThemeColor::HomeDeviceSuccessBackground, false),
          "completed button repaints its green background");
    check(control<QDoubleSpinBox>(page,"calibrationStageSeconds")->value()==600,"UI ten-minute default");
    auto *concentration = control<QDoubleSpinBox>(page, "calibrationStageConcentration");
    auto *addStage = control<QPushButton>(page, "calibrationAddStage");
    for (int i = 0; i < 4; ++i) addStage->click();
    r.service->synchronize();
    checkSteps({true, true, false, false, false, false});
    auto *stages = control<QTableWidget>(page, "calibrationStages");
    check(stages->rowCount() == 4, "four identical concentrations satisfy the add-stage indicator");
    auto *confirmed = control<QCheckBox>(page,"calibrationStableConfirmed");
    const auto originalStages = r.service->view().project.stages;
    confirmed->setChecked(true);
    stages->selectRow(1);
    check(!confirmed->isChecked(),"switching stage clears its stability confirmation");
    confirmed->setChecked(true);
    control<QPushButton>(page,"calibrationStageUp")->click();
    auto *note = control<QLineEdit>(page,"calibrationStageNote");
    auto *seconds = control<QDoubleSpinBox>(page,"calibrationStageSeconds");
    concentration->setValue(432);
    seconds->setValue(17);
    note->setText("same-stage");
    control<QPushButton>(page,"calibrationEditStage")->click();
    check(!confirmed->isChecked() && !control<QPushButton>(page,"calibrationStartStage")->isEnabled(),
          "editing the same stage immediately consumes confirmation before the command runs");
    control<QPushButton>(page,"calibrationStartStage")->click();
    r.service->synchronize();
    QApplication::processEvents();
    auto reordered = r.service->view().project.stages;
    check(reordered[0].id==originalStages[1].id && reordered[0].note=="same-stage" && reordered[1].note.isEmpty(),
          "queued move then edit targets the same stage ID");
    check(!r.service->view().acquiring && reordered[0].concentration==432 && reordered[0].configuredMs==17000,
          "an edited stage remains pending until stability is confirmed again");
    confirmed->setChecked(true);
    control<QPushButton>(page,"calibrationRemoveStage")->click();
    r.service->synchronize();
    QApplication::processEvents();
    check(!confirmed->isChecked() && r.service->view().project.stageIndex(originalStages[1].id)<0,
          "deletion falls back to a different stage without inheriting stability");
    const auto& neighbor = reordered[1];
    check(stages->currentRow()==0 && r.service->view().project.stages[0].id==neighbor.id &&
          concentration->value()==neighbor.concentration && seconds->value()==int(neighbor.configuredMs/1000) &&
          note->text()==neighbor.note, "deletion repopulates all three editors from the surviving neighbor");
    for (const auto& stage : r.service->view().project.stages) r.service->removeStage(stage.id);
    r.service->synchronize();
    checkSteps({true, false, false, false, false, false});
    concentration->setValue(100);
    control<QDoubleSpinBox>(page,"calibrationStageSeconds")->setValue(2);
    addStage->click();
    r.service->synchronize();
    checkSteps({true, true, false, false, false, false});
    check(stages->rowCount() == 1, "stage-centered UI");
    stages->selectRow(0);
    auto *stable = control<QCheckBox>(page, "calibrationStableConfirmed");
    auto *startStage = control<QPushButton>(page, "calibrationStartStage");
    check(!startStage->isEnabled(), "starting acquisition requires checking stability");
    stable->setChecked(true);
    check(startStage->isEnabled(), "checking stability enables start");
    stable->setChecked(false);
    check(!startStage->isEnabled(), "unchecking stability disables start again");
    r.pair(2,4);
    stable->setChecked(true);
    startStage->click();
    r.service->synchronize();
    check(!startStage->isEnabled() && !stable->isChecked(), "starting consumes the stability confirmation");
    control<QTabWidget>(page,"calibrationWorkspaces")->setCurrentIndex(2);page.hide();
    for(int i=0;i<4;++i){r.now+=500;r.pair(2,4);}check(r.service->view().project.stages[0].status=="complete","page changes and hiding never stop background acquisition");
    page.show();QApplication::processEvents();control<QTabWidget>(page,"calibrationWorkspaces")->setCurrentIndex(1);QApplication::processEvents();
    check(control<QLabel>(page,"calibrationAcquisitionRsd")->text().contains(QStringLiteral("816 nm · 30 秒 RSD 0.00%")),
          "acquisition scatter reports the selected stage and wavelength stability");
    auto *pointPosition=control<QLabel>(page,"calibrationPointPosition");
    check(pointPosition->text()=="#1 (1/4)","collection focuses the first raw sample");
    for (bool dark : {true,false}) {
        page.setTheme(dark,100); QApplication::processEvents();
        auto *confirm = control<QPushButton>(page,"calibrationConfirmReview");
        const auto image = confirm->grab().toImage();
        const auto bg = image.pixelColor(image.width()/2,qRound(4*image.devicePixelRatio()));
        check(confirm->isEnabled() && bg==appThemeColor(dark ? AppThemeColor::Primary : AppThemeColor::PrimaryHover,dark),
              "enabled review confirmation uses the theme orange in dark mode and blue in light mode");
        double maxContrast = 1;
        const double base = luminance(bg)+0.05;
        for (int y=image.height()/3; y<2*image.height()/3; ++y) for (int x=image.width()/5; x<4*image.width()/5; ++x) {
            const double ink = luminance(image.pixelColor(x,y))+0.05;
            maxContrast=std::max(maxContrast,std::max(ink/base,base/ink));
        }
        check(maxContrast>=4.5,"rendered confirmation text reaches 4.5:1 contrast");
    }
    control<QLineEdit>(page,"calibrationExclusionReason")->setText(QStringLiteral("软件测试审核"));control<QPushButton>(page,"calibrationExclude")->click();r.service->synchronize();QApplication::processEvents();
    check(r.service->view().project.stages[0].statistics(816).used==3,"UI exclusion reaches independent model");
    check(!control<QComboBox>(page,"calibrationReviewWave")->isEnabled(),"review stays on the selected wavelength");
    check(!page.findChild<QWidget*>("calibrationSession")&&!page.findChild<QWidget*>("calibrationImport"),"obsolete Session-import page removed");
    checkSteps({true, true, true, false, false, false});
    r.service->addStage(200, 2000);
    r.service->synchronize();
    checkSteps({true, true, false, false, false, false});
    auto *reviewStage = control<QComboBox>(page, "calibrationReviewStage");
    check(reviewStage->isVisible() && reviewStage->count() == 2, "review selector presents both stages");
    reviewStage->showPopup();
    QApplication::processEvents();
    auto *menu = control<VaporView::SingleLevelPopupMenu>(*reviewStage, "singleLevelComboPopupMenu");
    check(menu->isVisible() && menu->rows().size() == 2, "review stage popup opens with both stages");
    auto *secondStage = menu->rows().at(1);
    const auto geometry = menu->geometry();
    r.service->refreshFiles();
    r.service->synchronize();
    QApplication::processEvents();
    check(menu->isVisible() && menu->geometry() == geometry && menu->rows().at(1) == secondStage,
          "refresh keeps the open stage popup and its rows in place");
    secondStage->click();
    r.service->refreshFiles();
    r.service->synchronize();
    QApplication::processEvents();
    check(reviewStage->currentIndex() == 1 && stages->currentRow() == 1 && pointPosition->text()=="0/0",
          "one activation switches the reviewed samples and persists across refreshes");
    auto *confirmReview = control<QPushButton>(page, "calibrationConfirmReview");
    check(!confirmReview->isEnabled(), "review confirmation is available after collection");
    r.pair(4, 8);
    r.service->startStage(1);
    r.service->synchronize();
    for (int i = 0; i < 4; ++i) { r.now += 500; r.pair(4, 8); }
    checkSteps({true, true, true, false, false, false});
    confirmReview->click();
    r.service->synchronize();
    checkSteps({true, true, true, true, false, false});
    tabs->setCurrentIndex(2);
    check(control<QPushButton>(page, "calibrationFit")->isVisible(), "fit actions are on the fitting page");
    control<QPushButton>(page, "calibrationFit")->click();
    r.service->synchronize();
    checkSteps({true, true, true, true, true, false});
    r.service->generateFile(QStringLiteral("步骤指示测试"));
    r.service->synchronize();
    checkSteps({true, true, true, true, true, true});
    auto view = r.service->view();
    check(view.files.size() == 1 && !view.selected.valid, "generating alone completes the last step");
    check(view.drafts.size() == 1, "task saved one draft");
    r.service->openProject(view.drafts.first(), true);
    r.service->synchronize();
    checkSteps({true, true, true, true, true, true});
    r.service->fitProject();
    r.service->synchronize();
    checkSteps({true, true, true, true, true, false});
    tabs->setCurrentIndex(3);
    r.bus.setDevice(true, "fpga_virtual_tcp");
    r.service->synchronize();
    QApplication::processEvents();
    auto *savedFiles = control<QListWidget>(page,"calibrationFileList");
    savedFiles->setCurrentRow(0);
    r.service->synchronize();
    QApplication::processEvents();
    control<QPushButton>(page,"calibrationSelectFile")->click();
    r.service->synchronize();
    checkSteps({true, true, true, true, true, false});
    const auto selectionStatus = control<QLabel>(page,"calibrationStatus")->text();
    check(r.service->view().selected.filename == view.files.first() && !r.service->view().error &&
          !selectionStatus.contains(QStringLiteral("设备身份不同")) && !selectionStatus.contains(QStringLiteral("仅作参考")),
          "one click selects the simulator file on hardware without a device warning");
    r.bus.setDevice(true,r.transport);
    control<QPushButton>(page,"calibrationInspectFile")->click();
    r.service->synchronize();
    for (int i = 0; i < 4; ++i) QApplication::processEvents();
    const auto card = control<QFrame>(page,"calibrationFitCard");
    const auto channels = card->findChildren<QLabel *>();
    check(control<QLabel>(page,"calibrationMetadataTask")->toolTip() == view.project.name &&
          std::any_of(channels.begin(), channels.end(), [](auto *label){ return label->text().contains(QStringLiteral("816 nm 遥测")); }) &&
          std::none_of(channels.begin(), channels.end(), [](auto *label){ return label->text().contains(QStringLiteral("1368 nm 原位")); }),
          "file inspection shows the selected task and calibrated channel");
    compensationSelector->click();
    const auto receipt = VaporView::Session::harmonicReceptionTimeUs();
    r.service->noteSensor("PTB210", {{"valid", true}, {"pressure_pa",95000.0},
                                     {"host_received_utc_us",QString::number(receipt)}});
    r.service->noteSensor("HC2A", {{"valid", true}, {"temperature_c",30.0},
                                   {"host_received_utc_us",QString::number(receipt)}});
    r.now += 500;
    r.pair(4, 8);
    QApplication::processEvents();
    auto *environment = control<QLabel>(page,"calibrationCompensationEnvironment");
    auto *initial816 = control<QLabel>(page,"calibrationInitial816");
    auto *initial1368 = control<QLabel>(page,"calibrationInitial1368");
    check(environment->text().contains(QStringLiteral("950.00 hPa")) &&
          initial816->text() == QStringLiteral("5000 ppmv·m") && compensated816->text() == initial816->text() &&
          initial1368->text() == QStringLiteral("—") && compensated1368->text() == QStringLiteral("—"),
          "live preview uses fresh FPGA readings and preserves the calibrated integral");
    r.service->noteSensor("HC2A", {{"valid", true}, {"temperature_c",30.0},
                                   {"host_received_utc_us",QString::number(receipt - 3000000)}});
    r.now += 500;
    r.pair(4, 8);
    QApplication::processEvents();
    check(compensated1368->text() == QStringLiteral("—") && initial816->text() == QStringLiteral("5000 ppmv·m"),
          "stale temperature suppresses preview without discarding the initial concentration");
    waterSelector->click();
    r.service->addStage(300, 2000);
    r.service->synchronize();
    checkSteps({true, true, false, false, false, false});
    for(int scale:{100,130}){
        page.setTheme(scale==130,scale);page.resize(1280,1000);QApplication::processEvents();check(page.grab().width()>0,"actual Qt render available");
        auto *formula=control<QLabel>(page,"calibrationFormula");
        const auto image=card->grab().toImage();
        const auto background=image.pixelColor(image.width()/2,4);
        check(std::abs(background.lightness()-formula->palette().color(QPalette::WindowText).lightness())>80,
              "rendered formula text contrasts with its card in both themes");
    }
    page.setTheme(false,100);page.close();r.service->synchronize();
    largeReview();
    mainWindowFileHover();
    std::cout<<"Independent calibration UI software tests passed.\n";
}
