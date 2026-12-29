#include "CalibrationProject.h"
#include "shared/WaterCalibrationUnits.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace VaporView::Ground::Calibration
{
QString calibrationUtcNow() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
QString calibrationUuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
namespace
{
// Preserve Qt Compact JSON byte ordering/escaping without allocating another
// complete UTF-8 copy of a large project solely to calculate its digest.
class CanonicalJsonHash
{
public:
    void append(const QJsonValue& value)
    {
        int budget=128;
        if(small(value,budget)) {
            writeBytes(value.toJson(QJsonValue::JsonFormat::Compact));return;
        }
        if (value.isObject()) {
            writeBytes("{");bool first=true;const auto object=value.toObject();
            for(auto it=object.constBegin();it!=object.constEnd();++it) {
                if(!first)writeBytes(",");first=false;
                writeBytes(QJsonValue(it.key()).toJson(QJsonValue::JsonFormat::Compact));writeBytes(":");append(it.value());
            }
            writeBytes("}");
        } else if(value.isArray()) {
            writeBytes("[");bool first=true;
            for(const auto& item:value.toArray()) {if(!first)writeBytes(",");first=false;append(item);}
            writeBytes("]");
        } else writeBytes(value.toJson(QJsonValue::JsonFormat::Compact));
    }
    QByteArray result() {flush();return hash_.result().toHex();}
private:
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    QByteArray buffer_;
    static bool small(const QJsonValue& value,int& remaining)
    {
        if(--remaining<0)return false;
        if(value.isObject()) {
            const auto object=value.toObject();
            for(auto it=object.constBegin();it!=object.constEnd();++it)if(!small(it.value(),remaining))return false;
        } else if(value.isArray()) {
            for(const auto& item:value.toArray())if(!small(item,remaining))return false;
        }
        return true;
    }
    void flush() {hash_.addData(buffer_);buffer_.clear();}
    void writeBytes(QByteArrayView bytes)
    {
        if(buffer_.size()+bytes.size()>65536)flush();
        if(bytes.size()>65536)hash_.addData(bytes);
        else buffer_.append(bytes);
    }
};
bool date(const QString& s) { return QDateTime::fromString(s, Qt::ISODateWithMs).isValid(); }
QJsonObject parametersJson(const Fit& f)
{
    auto j = f.toJson(); j.remove("dataset"); j.remove("dataset_sha256"); return j;
}
bool finite(const QJsonObject& j, const char *key)
{ return j[QLatin1String(key)].isDouble() && std::isfinite(j[QLatin1String(key)].toDouble()); }
}
QByteArray calibrationDigest(const QJsonObject& object)
{
    CanonicalJsonHash hash;hash.append(object);return hash.result();
}
QJsonObject PeakRecord::toJson() const
{ QJsonObject j{{"task_id",taskId},{"stage_id",stageId},{"feature",feature.toJson()}, {"environment",environment.toJson()}, {"alignment",alignment},{"sensor_readings",sensorReadings()}}; if(!rawWave.isEmpty())j["raw_wave"]=rawWave;return j; }
QJsonObject PeakRecord::sensorReadings() const
{ return QJsonDocument::fromJson(sensorReadingsJson).object(); }
void PeakRecord::setSensorReadings(const QJsonObject& readings)
{ sensorReadingsJson=QJsonDocument(readings).toJson(QJsonDocument::Compact); }
PeakRecord PeakRecord::fromJson(const QJsonObject& j, QString *error)
{
    error->clear();
    PeakRecord r;
    r.rawWave=j["raw_wave"].toObject();
    r.taskId=j["task_id"].toString();r.stageId=j["stage_id"].toString();
    r.feature=HarmonicPeakFeature::fromJson(j["feature"].toObject(),error);
    if (!error->isEmpty()) return r;
    r.environment=Environment::fromJson(j["environment"].toObject(),error);
    r.alignment=j["alignment"].toString();
    r.setSensorReadings(j["sensor_readings"].toObject());
    if(!j["sensor_readings"].isObject()){*error=QStringLiteral("原始传感器来源记录无效");return r;}
    if (r.alignment!="unavailable" && r.alignment!="host_receipt_uncertain")
        *error=QStringLiteral("传感器时间对齐字段无效");
    return r;
}
QJsonObject ExclusionOperation::toJson() const
{ return {{"record_id",recordId},{"excluded",excluded},{"reason",reason},{"utc",utc},{"revision",revision}}; }
ConcentrationStage ConcentrationStage::create(double c, quint64 ms)
{ ConcentrationStage s; s.id=calibrationUuid(); s.concentration=c; s.configuredMs=ms; return s; }
bool ConcentrationStage::isExcluded(const QString& id) const
{
    for (auto i=operations.crbegin();i!=operations.crend();++i) if(i->recordId==id) return i->excluded;
    return false;
}
StageStatistics ConcentrationStage::statistics(int wave, quint64 fromHostTimeUs) const
{
    StageStatistics s;
    QSet<QString> excludedIds;
    for (const auto& op:operations) { if(op.excluded) excludedIds.insert(op.recordId); else excludedIds.remove(op.recordId); }
    long double mean=0, m2=0;
    for (const auto& row:samples.value(wave)) {
        if (row.feature.hostTimeUs < fromHostTimeUs) continue;
        ++s.raw;
        if (!row.feature.invalidReason().isEmpty()) { ++s.invalid; continue; }
        ++s.valid;
        if (excludedIds.contains(row.feature.id)) { ++s.excluded; continue; }
        const double v=row.feature.peak;
        if (!s.used) s.minimum=s.maximum=v;
        s.minimum=std::min(s.minimum,v); s.maximum=std::max(s.maximum,v);
        ++s.used; const long double delta=v-mean; mean+=delta/s.used; m2+=delta*(v-mean);
    }
    s.mean=double(mean); s.standardDeviation=s.used>1?std::sqrt(double(m2/(s.used-1))):0;
    return s;
}
QJsonObject StageStatistics::toJson() const
{
    return {{"raw",raw},{"valid",valid},{"invalid",invalid},{"excluded",excluded},{"used",used},
        {"mean",used?QJsonValue(mean):QJsonValue(QJsonValue::Null)},
        {"standard_deviation",used?QJsonValue(standardDeviation):QJsonValue(QJsonValue::Null)},
        {"minimum",used?QJsonValue(minimum):QJsonValue(QJsonValue::Null)},
        {"maximum",used?QJsonValue(maximum):QJsonValue(QJsonValue::Null)}};
}
QJsonObject ConcentrationStage::toJson() const
{
    QJsonObject channels, stats;
    for (int w:{816,1368}) {
        QJsonArray rows; for (const auto& r:samples.value(w)) rows.append(r.toJson());
        channels[QString::number(w)]=rows; stats[QString::number(w)]=statistics(w).toJson();
    }
    QJsonArray ops; for (const auto& o:operations) ops.append(o.toJson());
    QJsonObject j{{"id",id},{"concentration",concentration},{"note",note},{"status",status},
        {"configured_ms",QString::number(configuredMs)},{"effective_ms",QString::number(effectiveMs)},
        {"wall_ms",QString::number(wallMs)},{"started_utc",startedUtc},{"completed_utc",completedUtc},
        {"channels",channels},{"statistics",stats},{"exclusions",ops}};
    if(!sourceDraft.isEmpty())j["source_draft"]=sourceDraft;
    if(!acquisitionSettings.isEmpty())j["acquisition_settings"]=acquisitionSettings;
    if(!adcFiles.isEmpty())j["adc_files"]=adcFiles;
    if(!evidenceRuns.isEmpty())j["evidence_runs"]=evidenceRuns;
    return j;
}
QJsonObject StageFit::toJson() const
{
    QJsonArray ids, sd; for (const auto& id:stageIds) ids.append(id); for(double d:deviations) sd.append(d);
    return {{"parameters",parametersJson(parameters)},{"revision",revision},{"warning",warning},{"stage_ids",ids},{"standard_deviations",sd}};
}
CalibrationProject CalibrationProject::create(const QString& n, const QString& u, double pathM)
{
    CalibrationProject p; p.id=calibrationUuid(); p.name=n; p.unit=u; p.cellPathM = pathM; p.createdUtc=calibrationUtcNow();
    p.softwareVersion=QCoreApplication::applicationVersion(); return p;
}
CalibrationProject CalibrationProject::fromManualFormula(const QString& name, int wavelength, const QString& formula, QString *error, QPair<QString, QString> *coefficients)
{
    if (wavelength != 1368) { *error=QStringLiteral("仅支持 1368 nm 原位定标"); return {}; }
    QString text = formula.trimmed().normalized(QString::NormalizationForm_KC);
    text.replace(QChar(0x2212), '-');
    // Match numeric literals as tokens so embedded whitespace cannot change their value.
    static const QString number = QStringLiteral(R"((?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)");
    static const QRegularExpression pattern(QStringLiteral(
        R"(^\s*(?:CL\s*=\s*)?(\()?\s*([+-]?%1)\s*(?:[*×]\s*)?R(?:\s*([+-])\s*(%1))?\s*(\))?\s*(?:ppmv?\s*[·⋅*]\s*m)?\s*$)").arg(number),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = pattern.match(text);
    bool slopeOk = false, offsetOk = true;
    const double slope = match.captured(2).toDouble(&slopeOk);
    double offset = match.hasCaptured(4) ? match.captured(4).toDouble(&offsetOk) : 0;
    if (match.captured(3) == "-") offset = -offset;
    if (!match.hasMatch() || match.hasCaptured(1) != match.hasCaptured(5) || !slopeOk || !offsetOk ||
        !std::isfinite(slope) || !std::isfinite(offset)) {
        *error = QStringLiteral("请输入线性积分浓度公式，例如 CL = (6895R − 1364) ppm·m");
        return {};
    }
    auto project = create(name.trimmed(), WaterCalibrationUnits::integratedColumn);
    project.origin = QStringLiteral("manual_formula");
    project.wavelengthNm = wavelength;
    project.manualFormula = formula.trimmed();
    auto& fit = project.fits[wavelength];
    fit.revision = project.revision;
    fit.parameters.id = calibrationUuid();
    fit.parameters.createdUtc = project.createdUtc;
    fit.parameters.a = slope;
    fit.parameters.b = offset;
    *error = project.validate(true);
    if (coefficients && error->isEmpty())
        *coefficients = {match.captured(2), match.hasCaptured(4) ? match.captured(3) + match.captured(4) : QStringLiteral("0")};
    return project;
}
int CalibrationProject::stageIndex(const QString& stageId) const
{
    for (int i = 0; i < stages.size(); ++i)
        if (stages[i].id == stageId) return i;
    return -1;
}

bool CalibrationProject::hasCurrentFitGroup(const QMap<int, StageFit>& group) const
{
    const auto waves = wavelengths();
    if (id.isEmpty() || group.isEmpty() || group.size() != waves.size()) return false;
    const auto& ids = group.first().stageIds;
    const bool imported = origin == "legacy_import";
    if (imported) {
        if (!stages.isEmpty() || legacyFits.size() != 1 || !ids.isEmpty()) return false;
    } else if (ids.isEmpty()) return false;
    for (const int wave : waves) {
        const auto active = fits.constFind(wave);
        const auto chosen = group.constFind(wave);
        if (active == fits.cend() || active->revision != revision || chosen == group.cend() ||
            chosen->revision != revision || chosen->stageIds != ids) return false;
        if (imported && chosen->parameters.id != active->parameters.id) return false;
    }
    return true;
}

QList<int> CalibrationProject::wavelengths() const
{
    return {1368};
}
bool CalibrationProject::allStagesCollected() const
{
    bool hasStage = false;
    for (const auto& stage : stages) {
        if (stage.status == QStringLiteral("abandoned")) continue;
        if (stage.status != QStringLiteral("complete")) return false;
        hasStage = true;
    }
    return hasStage;
}
void CalibrationProject::invalidateFits()
{
    ++revision;
    fits.clear();
    reviewComplete = false;
    fileGenerated = false;
}
bool CalibrationProject::exclude(const QString& sid,int w,const QSet<QString>& ids,bool excluded,const QString& reason,QString *error)
{
    if (w != 1368) { *error=QStringLiteral("仅支持原位通道审核"); return false; }
    for (auto& stage:stages) if(stage.id==sid) {
        QSet<QString> available; for(const auto& r:stage.samples.value(w)) available.insert(r.feature.id);
        if(ids.isEmpty() || !available.contains(ids)) { *error=QStringLiteral("请选择当前波长的有效记录标识"); return false; }
        invalidateFits();
        for(const auto& id:ids) stage.operations.append({id,reason,calibrationUtcNow(),excluded,revision});
        return true;
    }
    *error=QStringLiteral("阶段不存在"); return false;
}
QString CalibrationProject::stageUnit() const
{
    return unit == WaterCalibrationUnits::integratedColumn ? QStringLiteral("ppmv") : unit;
}
QString CalibrationProject::outputUnit(int wavelength) const
{
    return legacyColumnOnly && wavelength == 1368 ? stageUnit() : unit;
}
double CalibrationProject::referenceConcentration(int wavelength, const ConcentrationStage& stage) const
{
    return outputUnit(wavelength) == WaterCalibrationUnits::integratedColumn
        ? stage.concentration * cellPathM : stage.concentration;
}
QMap<int,QString> CalibrationProject::fit(const QSet<QString>& stagesToFit, const std::function<void(int, int)>& progress)
{
    if (wavelengthNm != 1368) return {{wavelengthNm, QStringLiteral("仅支持 1368 nm 原位定标")}};
    fileGenerated = false;
    QMap<int,QString> errors;
    int done = 0;
    const int total = wavelengths().size() * stages.size();
    for(int w:wavelengths()) {
        QVector<QPair<double,double>> points; StageFit f;
        for(const auto& s:stages) {
            if (progress) progress(done++, total);
            if (s.status != "complete" || (!stagesToFit.isEmpty() && !stagesToFit.contains(s.id))) continue;
            const auto stats=s.statistics(w); if(!stats.used) continue;
            points.append({stats.mean,referenceConcentration(w,s)}); f.stageIds.append(s.id); f.deviations.append(stats.standardDeviation);
        }
        if (!stagesToFit.isEmpty() && f.stageIds.size() != stagesToFit.size()) {
            fits.remove(w);
            errors[w] = QStringLiteral("所选阶段必须已完成且含有该波长的有效数据");
            continue;
        }
        auto result=fitLinearPoints(points);
        if(!result.success) { fits.remove(w); errors[w]=result.error; continue; }
        f.parameters=result.fit; f.parameters.id=calibrationUuid(); f.parameters.createdUtc=calibrationUtcNow();
        f.revision=revision;
        if(result.fit.concentrationCount<3) f.warning=QStringLiteral("仅两个浓度水平，无法充分评估残差；建议至少三个浓度水平");
        fits[w]=f;
    }
    if (progress) progress(total, total);
    return errors;
}
Fit CalibrationProject::calculationFit(int w) const
{
    auto f=fits.value(w).parameters;
    f.dataset.id=id; f.dataset.name=name; f.dataset.unit=outputUnit(w); f.dataset.revision=revision;
    f.dataset.wavelengthNm=w; f.dataset.channel=channelForWavelength(w);
    return f;
}
QString CalibrationProject::validate(bool requireFits) const
{
    if (origin != "manual_formula" && unit == WaterCalibrationUnits::integratedColumn && (!std::isfinite(cellPathM) || cellPathM <= 0))
        return QStringLiteral("请输入大于零的气室有效光程（m）");
    if (wavelengthNm != 1368) return QStringLiteral("仅支持 1368 nm 原位定标");
    if(QUuid(id).isNull() || name.trimmed().isEmpty() || !date(createdUtc) || revision<1 ||
       (unit!=WaterCalibrationUnits::integratedColumn && unit!="ppmv" && unit!="mol/mol" && unit!="mg/m3")) return QStringLiteral("任务标识、名称、时间、修订或单位无效");
    if(hardwareMapping!=QJsonObject{{"816",0x31},{"1368",0x30}}) return QStringLiteral("固定光路映射不兼容：1368 nm=DLIA0/0x30");
    if (origin == "manual_formula") {
        if (!wavelengthNm || unit != WaterCalibrationUnits::integratedColumn || legacyColumnOnly || cellPathM != 0 || replayEnd ||
            !stages.isEmpty() || !legacyFits.isEmpty() || fits.size() != 1 || !fits.contains(wavelengthNm) || manualFormula.isEmpty())
            return QStringLiteral("手动定标需要单一波长和积分浓度公式");
        const auto& fit = fits[wavelengthNm];
        if (fit.revision != revision || QUuid(fit.parameters.id).isNull() || !date(fit.parameters.createdUtc) ||
            !std::isfinite(fit.parameters.a) || !std::isfinite(fit.parameters.b)) return QStringLiteral("手动定标系数或标识无效");
        return {};
    }
    if(origin!="live_acquisition" && origin!="software_test" && origin!="legacy_import") return QStringLiteral("未知任务来源");
    QSet<QString> stageIds, recordIds;
    for(const auto& s:stages) {
        if(QUuid(s.id).isNull() || stageIds.contains(s.id) || !std::isfinite(s.concentration) || s.concentration<0 ||
           !s.configuredMs || s.effectiveMs>s.configuredMs || s.wallMs<s.effectiveMs ||
           !QStringList{"pending","acquiring","paused","incomplete","complete","abandoned"}.contains(s.status) ||
           (s.status=="complete" && (s.effectiveMs!=s.configuredMs || !date(s.completedUtc))) ||
           (s.status!="pending" && !date(s.startedUtc))) return QStringLiteral("阶段状态、时间或浓度无效");
        stageIds.insert(s.id); QSet<QString> local;
        for(int w:{816,1368}) for(const auto& r:s.samples.value(w)) {
            if(wavelengthNm && w!=wavelengthNm) return QStringLiteral("阶段含有其他波长的样本");
            const auto err=r.feature.sourceError(); if(!err.isEmpty()) return err;
            if(QUuid(r.taskId).isNull() || r.stageId!=s.id || r.feature.channel!=channelForWavelength(w) || recordIds.contains(r.feature.id))
                return QStringLiteral("样本通道、阶段标识错误或周期重复");
            recordIds.insert(r.feature.id); local.insert(r.feature.id);
        }
        int previous=0;
        for(const auto& op:s.operations) {
            if(!local.contains(op.recordId) || op.revision<previous || op.revision>revision || op.revision<1 || !date(op.utc)) return QStringLiteral("人工审核日志无效");
            previous=op.revision;
        }
    }
    for(auto it=fits.cbegin();it!=fits.cend();++it)
        if(!wavelengths().contains(it.key())) return QStringLiteral("任务含有其他波长的拟合结果");
    for(int w:wavelengths()) {
        if(!fits.contains(w)) { if(requireFits) return QStringLiteral("%1 nm 缺少有效拟合结果").arg(w); else continue; }
        const auto& f=fits[w]; const auto& v=f.parameters;
        if(f.revision!=revision || v.model!="linear" || v.modelVersion!=1 || QUuid(v.id).isNull() || !date(v.createdUtc) ||
           !std::isfinite(v.a) || !std::isfinite(v.b) || !std::isfinite(v.rMin) || !std::isfinite(v.rMax) || v.rMin>=v.rMax ||
           !std::isfinite(v.cMin) || !std::isfinite(v.cMax) || v.cMin<0 || v.cMin>=v.cMax || v.sampleCount<2 || v.concentrationCount<2)
            return QStringLiteral("%1 nm 拟合无效或对应旧修订").arg(w);
    }
    return {};
}
QJsonObject CalibrationProject::toJson() const
{
    QJsonArray ss, legacy; for(const auto& s:stages) ss.append(s.toJson()); for(const auto& f:legacyFits) legacy.append(f.toJson());
    QJsonObject ff; for(auto i=fits.begin();i!=fits.end();++i) ff[QString::number(i.key())]=i->toJson();
    QJsonObject project{{"id",id},{"name",name},{"unit",unit},{"created_utc",createdUtc},{"software_version",softwareVersion},
        {"origin",origin},{"parent_file_id",parentFileId},{"revision",revision},
        {"hardware_mapping",hardwareMapping},{"peak_algorithm","h2_over_cycle_mean_h1_v2"},{"model","validation_linear_v1"},
        {"compensation","unconfigured"},{"stages",ss},{"fits",ff},{"legacy_fits",legacy}};
    if (origin == "manual_formula") {
        const auto& f = fits[wavelengthNm].parameters;
        project["manual_formula"] = manualFormula;
        project["fits"] = QJsonObject{{QString::number(wavelengthNm), QJsonObject{{"revision",revision},
            {"parameters", QJsonObject{{"id",f.id},{"created_utc",f.createdUtc},{"model",f.model},
                                      {"model_version",f.modelVersion},{"a",f.a},{"b",f.b}}}}}};
    } else if (unit == WaterCalibrationUnits::integratedColumn) {
        project["stage_unit"] = stageUnit();
        project["cell_effective_path_m"] = cellPathM;
        project["channel_units"] = QJsonObject{{"816",outputUnit(816)},{"1368",outputUnit(1368)}};
    }
    if(replayEnd){project["peak_algorithm"]="windowed_h2_over_cycle_mean_h1_v2";project["first_point"]=replayFirst;project["end_point"]=replayEnd;}
    if(wavelengthNm) project["wavelength_nm"]=wavelengthNm;
    return project;
}
CalibrationProject CalibrationProject::fromJson(QJsonObject j,QString *error,const CalibrationReadObserver& observer)
{
    error->clear();
    CalibrationProject p;
    const bool historical = !j.contains("wavelength_nm");
    if(j.contains("wavelength_nm")) {
        p.wavelengthNm=j["wavelength_nm"].toInt(-1);
        if(p.wavelengthNm!=1368) { *error=QStringLiteral("定标波长无效");return p; }
    }
    p.id=j["id"].toString();p.name=j["name"].toString();p.unit=j["unit"].toString();p.createdUtc=j["created_utc"].toString();
    p.softwareVersion=j["software_version"].toString();p.origin=j["origin"].toString();p.parentFileId=j["parent_file_id"].toString();
    p.revision=j["revision"].toInt();p.hardwareMapping=j["hardware_mapping"].toObject();
    if(j["peak_algorithm"]=="windowed_h2_over_cycle_mean_h1_v2") {
        p.replayFirst=j["first_point"].toInt(-1);p.replayEnd=j["end_point"].toInt(-1);
        if(p.replayFirst<0 || p.replayEnd<=p.replayFirst){*error=QStringLiteral("离线取峰窗口无效");return p;}
    }
    if(!j["stages"].isArray() || !j["fits"].isObject() || !j["legacy_fits"].isArray() ||
       (!p.replayEnd && j["peak_algorithm"]!="h2_over_cycle_mean_h1_v2") || j["model"]!="validation_linear_v1" || j["compensation"]!="unconfigured") {
        *error=QStringLiteral("任务 schema 或算法版本不兼容"); return p;
    }
    if (p.unit == WaterCalibrationUnits::integratedColumn) {
        p.cellPathM = j["cell_effective_path_m"].toDouble();
        p.legacyColumnOnly = j["channel_units"].toObject()["1368"] == "ppmv";
    }
    if (p.origin != "manual_formula" && p.unit == WaterCalibrationUnits::integratedColumn &&
        (j["stage_unit"] != p.stageUnit() || !std::isfinite(p.cellPathM) || p.cellPathM <= 0 ||
         j["channel_units"].toObject() != QJsonObject{{"816",p.outputUnit(816)},{"1368",p.outputUnit(1368)}})) {
        *error=QStringLiteral("柱浓度定标的标气单位、有效光程或输出单位无效"); return p;
    }
    auto stages=j.take("stages").toArray();
    // Detach the small header from removed raw-array storage before consuming
    // stages, so a decoded stage can be released as its native records are built.
    j=QJsonDocument::fromJson(QJsonDocument(j).toJson(QJsonDocument::Compact)).object();
    while(!stages.isEmpty()) {
        const auto o=stages.takeAt(0).toObject(); ConcentrationStage s;
        s.id=o["id"].toString();s.note=o["note"].toString();s.status=o["status"].toString();
        s.sourceDraft=o["source_draft"].toString();
        s.evidenceRuns=o["evidence_runs"].toArray();
        s.acquisitionSettings=o["acquisition_settings"].toArray();
        s.adcFiles=o["adc_files"].toArray();
        s.startedUtc=o["started_utc"].toString();s.completedUtc=o["completed_utc"].toString();s.concentration=o["concentration"].toDouble(-1);
        bool ok=true;
        const auto ms=[&](const char *key) { bool parsed=false;auto n=o[QLatin1String(key)].toString().toULongLong(&parsed);ok&=parsed;return n; };
        s.configuredMs=ms("configured_ms");s.effectiveMs=ms("effective_ms");s.wallMs=ms("wall_ms");
        if(!ok || !finite(o,"concentration") || !o["exclusions"].isArray()) { *error=QStringLiteral("阶段字段类型错误");return p; }
        // v1 reserves both keys. Ignore historical CH1 records before decoding live features.
        QSet<QString> remoteIds;
        const auto remote = o.value("channels").toObject().value("816");
        if (!remote.isArray() || (!historical && !remote.toArray().isEmpty())) {
            *error=QStringLiteral("阶段含有其他波长的样本或通道字段无效"); return p;
        }
        if (!o["exclusions"].toArray().isEmpty()) {
            for (const auto& row : remote.toArray())
                remoteIds.insert(row.toObject()["feature"].toObject()["id"].toString());
        }
        for(int w:p.wavelengths()) {
            const auto a=o.value("channels").toObject().value(QString::number(w));
            if(!a.isArray() || a.toArray().size()>2000000) { *error=QStringLiteral("样本数组无效或过大");return p; }
            s.samples[w].reserve(a.toArray().size());
            for(const auto& row:a.toArray()) {
                auto r=PeakRecord::fromJson(row.toObject(),error);if(!error->isEmpty()) return p;
                s.samples[w].append(r);
            }
        }
        for(const auto& op:o["exclusions"].toArray()) {
            if (remoteIds.contains(op.toObject()["record_id"].toString())) continue;
            const auto x=op.toObject();if(!x["excluded"].isBool()) { *error=QStringLiteral("排除状态类型错误");return p; }
            if (x.contains("reason") && !x["reason"].isString()) { *error=QStringLiteral("排除原因必须为字符串");return p; }
            s.operations.append({x["record_id"].toString(),x["reason"].toString(),x["utc"].toString(),x["excluded"].toBool(),x["revision"].toInt()});
        }
        if(observer)observer("stage_records");
        for(int w:p.wavelengths()) if(o["statistics"].toObject()[QString::number(w)]!=s.statistics(w).toJson()) {
            *error=QStringLiteral("阶段统计与原始数据不一致");return p;
        }
        p.stages.append(s);
        if(observer)observer("stage_statistics");
    }
    for(const auto& v:j["legacy_fits"].toArray()) {
        if (historical && v.toObject()["dataset"].toObject()["wavelength_nm"] == 816) continue;
        auto f=Fit::fromJson(v.toObject(),error);if(!error->isEmpty()) return p;p.legacyFits.append(f);
    }
    if (p.origin == "manual_formula") {
        if (historical) { *error=QStringLiteral("手动定标缺少原位波长"); return p; }
        p.manualFormula = j["manual_formula"].toString();
        auto parsed = fromManualFormula(p.name, p.wavelengthNm, p.manualFormula, error);
        if (!error->isEmpty()) return p;
        auto& fit = parsed.fits[p.wavelengthNm];
        const auto parameters = j["fits"].toObject()[QString::number(p.wavelengthNm)].toObject()["parameters"].toObject();
        fit.parameters.id = parameters["id"].toString();
        fit.parameters.createdUtc = parameters["created_utc"].toString();
        fit.revision = p.revision;
        p.fits.insert(p.wavelengthNm, fit);
        *error = p.validate(true);
        if (error->isEmpty() && p.toJson()["fits"] != j["fits"]) *error = QStringLiteral("手动公式与定标系数不匹配");
        return p;
    }
    CalibrationProject expected=p;
    if(p.origin=="legacy_import") {
        if(p.legacyFits.size()!=1 || !p.stages.isEmpty()) { *error=QStringLiteral("旧版导入须保留原位 Fit，不得伪造采集阶段");return p; }
        expected=importLegacy(p.legacyFits.first(),error);if(!error->isEmpty()) return p;
    }
    QSet<QString> previousStages;
    const auto fits=j["fits"].toObject();
    for(auto i=fits.begin();i!=fits.end();++i) {
        if (historical && i.key()=="816") continue;
        bool ok=false;const int w=i.key().toInt(&ok);const auto saved=i.value().toObject();const auto param=saved["parameters"].toObject();
        if (p.origin != "legacy_import") {
            QSet<QString> ids;
            for (const auto& id : saved["stage_ids"].toArray()) ids.insert(id.toString());
            if (ids.isEmpty()) { *error = QStringLiteral("拟合缺少阶段来源"); return p; }
            if (ids != previousStages) { expected.fit(ids); previousStages = ids; }
        }
        if(!ok || !expected.fits.contains(w)) { *error=QStringLiteral("拟合波长或输入数据无效");return p; }
        auto f=expected.fits[w];
        const auto expectedParams=parametersJson(f.parameters);
        for(auto k=expectedParams.begin();k!=expectedParams.end();++k) {
            if(k.key()=="id" || k.key()=="created_utc") continue;
            if(param[k.key()]!=k.value()) { *error=QStringLiteral("拟合参数与阶段均值不一致：%1").arg(k.key());return p; }
        }
        f.parameters.id=param["id"].toString();f.parameters.createdUtc=param["created_utc"].toString();f.revision=saved["revision"].toInt();
        if(saved["stage_ids"]!=f.toJson()["stage_ids"] || saved["standard_deviations"]!=f.toJson()["standard_deviations"] || saved["warning"]!=f.warning) {
            *error=QStringLiteral("拟合来源或质量提示不一致");return p;
        }
        p.fits[w]=f;
    }
    if(observer)observer("refit");
    *error=p.validate();
    if (!error->isEmpty() || !historical) return p;
    if ((!fits.isEmpty() && !p.fits.contains(1368)) ||
        (p.fits.isEmpty() && std::none_of(p.stages.cbegin(), p.stages.cend(), [](const auto& stage) {
            return !stage.samples.value(1368).isEmpty();
        }))) {
        *error=QStringLiteral("旧版文件缺少 1368 nm 原位数据");
        return p;
    }
    return p;
}
CalibrationProject CalibrationProject::importLegacy(const Fit& f,QString *error)
{
    error->clear();
    auto p=create(f.dataset.name, f.dataset.unit);p.origin="legacy_import";
    if(f.dataset.wavelengthNm!=1368 || !f.dataset.hardwareMappingError().isEmpty()) {
        *error=QStringLiteral("旧版参数与原位固定通道不兼容");return p;
    }
    Fit::fromJson(f.toJson(),error);if(!error->isEmpty()) return p;
    p.legacyFits.append(f);
    StageFit sf;sf.parameters=f;sf.revision=p.revision;
    sf.warning=QStringLiteral("旧版导入：缺失的原始阶段和采集时长未重建");p.fits[f.dataset.wavelengthNm]=sf;
    return p;
}
}
