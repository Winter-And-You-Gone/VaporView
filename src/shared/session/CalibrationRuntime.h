#pragma once
#include "shared/session/HarmonicWaveform.h"
#include "shared/WaterCalibrationUnits.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>
#include <cmath>

namespace VaporView::Session
{
inline double evaluateWaterLinear(double a,double b,double peak) {return std::fma(a,peak,b);}
inline QByteArray runtimeCalibrationDigest(const QJsonObject& j)
{return QCryptographicHash::hash(QJsonDocument(j).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex();}
inline QString validateCalibrationDocument(const QJsonObject& document, bool requireIntegratedUnit, bool historical)
{
    auto j=document;const auto sha=j.take("sha256").toString();
    if(j["schema_version"]!=1 || j["kind"]!="water_runtime_parameters" || sha.toLatin1()!=runtimeCalibrationDigest(j) ||
       QUuid(j["file_id"].toString()).isNull() || !QRegularExpression("^[a-f0-9]{64}$").match(j["file_sha256"].toString()).hasMatch() ||
       j["peak_algorithm"]!="h2_over_cycle_mean_h1_v2" || j["model"]!="validation_linear_v1" || j["compensation"]!="unconfigured")
        return QStringLiteral("定标运行参数 schema、模型版本或摘要无效");
    if(j["hardware_mapping"].toObject()!=QJsonObject{{"816",0x31},{"1368",0x30}} ||
       QUuid(j["task_id"].toString()).isNull() || j["task_name"].toString().trimmed().isEmpty() ||
       !QDateTime::fromString(j["created_utc"].toString(),Qt::ISODateWithMs).isValid())
        return QStringLiteral("定标任务元数据或硬件映射无效");
    if (j.contains("temperature_pressure_factor") && j["temperature_pressure_factor"] != 1.0)
        return QStringLiteral("当前温压补偿系数必须为 1");
    if (j.contains("cell_effective_path_m")) {
        const double path = j["cell_effective_path_m"].toDouble();
        if (!std::isfinite(path) || path <= 0) return QStringLiteral("气室有效光程无效");
    }
    const int selected=j.contains("wavelength_nm") ? j["wavelength_nm"].toInt(-1) : 0;
    if (!historical && (selected != 1368 || j.contains("companion"))) return QStringLiteral("仅支持 1368 nm 原位定标");
    if(j.contains("wavelength_nm") && selected!=816 && selected!=1368) return QStringLiteral("定标波长无效");
    if (j.contains("companion")) {
        const auto other = j["companion"].toObject();
        if (!selected || other.contains("companion") || other["wavelength_nm"].toInt() != (selected == 816 ? 1368 : 816))
            return QStringLiteral("双文件的定标光路不匹配");
        const auto error = validateCalibrationDocument(other, requireIntegratedUnit, historical);
        if (!error.isEmpty()) return error;
    }
    if(j["channels"].toObject().size()!=(selected ? 1 : 2)) return QStringLiteral("定标通道数与波长不符");
    const QString columnUnit = j["channels"].toObject()[selected==1368?"1368":"816"].toObject()["unit"].toString();
    for(int w:{816,1368}) {
        if(selected && selected!=w) continue;
        const auto p=j["channels"].toObject()[QString::number(w)].toObject();
        if(p["wavelength"]!=w || p["channel"]!=(w==816?0x31:0x30) || p["model"]!="linear" || p["model_version"]!=1 ||
           QUuid(p["parameter_id"].toString()).isNull())return QStringLiteral("定标参数缺失或固定光路不兼容");
        for (const auto *key : {"a", "b"})
            if (!p[QLatin1String(key)].isDouble() || !std::isfinite(p[QLatin1String(key)].toDouble())) return QStringLiteral("线性系数无效");
        if (j["origin"] == "manual_formula") {
            if (!selected || p["unit"] != WaterCalibrationUnits::integratedColumn || j["source_origin"] != "manual_formula")
                return QStringLiteral("手动公式的定标光路、单位或来源无效");
        } else {
            for(const auto *key:{"r_min","r_max","c_min","c_max","r_squared","rmse","sample_count","concentration_count"})
                if(!p[QLatin1String(key)].isDouble() || !std::isfinite(p[QLatin1String(key)].toDouble()))return QStringLiteral("定标参数包含无效数值");
            for(const auto *key:{"sample_count","concentration_count"}) {
                const auto n=p[QLatin1String(key)].toDouble();
                if(n<2 || n>INT_MAX || std::floor(n)!=n)return QStringLiteral("拟合阶段/浓度水平数量无效");
            }
            if(p["rmse"].toDouble()<0 || p["concentration_count"].toDouble()>p["sample_count"].toDouble())return QStringLiteral("拟合统计无效");
            if(p["r_min"].toDouble()>=p["r_max"].toDouble() || p["c_min"].toDouble()<0 || p["c_min"].toDouble()>=p["c_max"].toDouble())
                return QStringLiteral("定标适用范围无效");
        }
        const auto u=p["unit"].toString();
        if (requireIntegratedUnit && u != WaterCalibrationUnits::integratedColumn)
            return QStringLiteral("在线测量要求定标单位为 ppmv·m");
        if ((u!="ppmv" && u!="mol/mol" && u!="mg/m3" && u!=WaterCalibrationUnits::integratedColumn) ||
            (u != columnUnit && !(w == 1368 && columnUnit == WaterCalibrationUnits::integratedColumn && u == "ppmv"))) return QStringLiteral("浓度单位与波长不兼容");
    }
    return {};
}
inline QString validateRuntimeCalibration(const QJsonObject& document, bool requireIntegratedUnit = false)
{
    return validateCalibrationDocument(document, requireIntegratedUnit, false);
}
inline QString validateSessionRuntimeSnapshot(const QJsonObject& snapshot, bool requireIntegratedUnit = false)
{
    const auto runtime=snapshot["runtime"].toObject();const auto error=validateCalibrationDocument(runtime, requireIntegratedUnit, !requireIntegratedUnit);
    if(!error.isEmpty())return error;
    if(snapshot["kind"]!="vaporview_session_calibration" || snapshot["schema_version"]!=1 ||
        snapshot["file_id"]!=runtime["file_id"] || snapshot["file_sha256"]!=runtime["file_sha256"])
        return QStringLiteral("Session 定标快照与运行参数来源不一致");
    return {};
}
// Shared numeric predictor used by WaterCalibration::calculate and the headless
// Sky recorder. Model selection, identity and source checks precede this call.
inline bool calculateWaterInitial(double a,double b,double peak,
                                 double& initial,QString& status)
{
    if(!std::isfinite(peak)) {status=QStringLiteral("没有有效的完整周期峰值");return false;}
    initial=evaluateWaterLinear(a,b,peak);
    if(!std::isfinite(initial) || initial<0) {status=QStringLiteral("初始浓度非有限或小于零");return false;}
    status = QStringLiteral("有效浓度（默认温压补偿）");
    return true;
}
inline QString concentrationRecordId(const QString& session, quint32 channel, quint64 sequence)
{
    const auto key = session + '|' + QString::number(channel) + '|' + QString::number(sequence);
    return QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex());
}
inline QJsonObject calculateRuntimeConcentration(const QJsonObject& runtime,const QString& session,
    quint64 host,quint64 sequence,const HarmonicLayout& l,const FpgaWave::NormalizedFeature& f)
{
    if (l.channel != 0x30 || runtime["wavelength_nm"] != 1368 || runtime.contains("companion")) return {};
    constexpr int w = 1368;
    const auto p=runtime["channels"].toObject()["1368"].toObject();
    if (p["channel"] != 0x30 || p["wavelength"] != w) return {};
    double initial=std::numeric_limits<double>::quiet_NaN();QString status;
    bool valid=(f.quality&~quint32(InvalidReference))==0 && f.validPoints>0 && f.peakIndex>=0 && quint64(f.peakIndex)<l.originalPoints;
    if(p.isEmpty()){valid=false;status=QStringLiteral("该波长未定标");}
    else if(valid)valid=calculateWaterInitial(p["a"].toDouble(),p["b"].toDouble(),f.peak,initial,status);
    else status=QStringLiteral("周期质量不合格（flags=%1）").arg(f.quality);
    QJsonObject result{{"session_id",session},{"record_id",concentrationRecordId(session,l.channel,sequence)},{"wavelength_nm",w},{"fpga_channel",l.channel},
        {"host_time_us",QString::number(host)},{"fpga_tick",QString::number(l.fpgaTick)},
        {"cycle_id",double(l.cycle)},{"segment_id",QString::number(l.segment)},{"waveform_sequence",QString::number(sequence)},
        {"peak",std::isfinite(f.peak)?QJsonValue(f.peak):QJsonValue(QJsonValue::Null)},
        {"initial_concentration",valid?QJsonValue(initial):QJsonValue(QJsonValue::Null)},
        {"valid",valid},{"status",status},{"quality_flags",double(f.quality)},
        {"original_points",double(l.originalPoints)},{"valid_points",double(f.validPoints)},{"peak_index",double(f.peakIndex)},{"compensated",true},
        {"compensation_status",QStringLiteral("默认温压补偿")},{"environment_status","unavailable"},
        {"vcal_file_id",runtime["file_id"]},{"vcal_sha256",runtime["file_sha256"]},
        {"model_parameters",p},{"unit",p["unit"]},{"model_version",1},{"origin",runtime["origin"]}};
    if (runtime.contains("temperature_pressure_factor")) result["temperature_pressure_factor"]=1.0;
    result["sha256"]=QString::fromLatin1(runtimeCalibrationDigest(result));return result;
}
}
