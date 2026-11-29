#pragma once

#include "geo/TrajectoryHeatmap.h"
#include <QMap>
#include <QString>
#include <array>
#include <cmath>
#include <optional>

// All keys are microseconds on the acquisition host, including remote telemetry.
struct FlightMeasurements {
    static constexpr quint64 toleranceUs = 1'000'000;
    enum Field { Altitude, Temperature, Humidity, Pressure, Distance, InSitu, Column, FieldCount };
    template<class T> struct Series {
        QMap<quint64,T> values;
        void add(quint64 time, const T& value) {
            if (!time) return;
            values.insert(time,value);
            while (values.size() > 8192 || values.lastKey()-values.firstKey() > 15*toleranceUs)
                values.erase(values.begin());
        }
        std::optional<T> nearest(quint64 time) const {
            auto after=values.lowerBound(time), best=after;
            if (after!=values.cbegin()) {
                const auto before=std::prev(after);
                if (after==values.cend() || time-before.key()<=after.key()-time) best=before;
            }
            if (best==values.cend() || std::max(time,best.key())-std::min(time,best.key())>toleranceUs) return {};
            return best.value();
        }
    };
    std::array<Series<double>,FieldCount> fields;
    std::array<Series<VaporView::Geo::TrajectoryHeatValues::TecStatus>,2> tec;
    double altitude(quint64 time) const {
        const auto& heights=fields[Altitude].values;
        const auto after=heights.lowerBound(time);
        if (after==heights.cend()) return qQNaN();
        if (after.key()==time) return *after;
        if (after==heights.cbegin() || after.key()-time>toleranceUs) return qQNaN();
        const auto before=std::prev(after);
        if (time-before.key()>toleranceUs) return qQNaN();
        return *before+(*after-*before)*double(time-before.key())/double(after.key()-before.key());
    }
    VaporView::Geo::TrajectoryHeatValues at(quint64 time) const {
        VaporView::Geo::TrajectoryHeatValues h;
        const auto get=[&](Field f){ return fields[f].nearest(time).value_or(qQNaN()); };
        h.temperatureC=get(Temperature); h.humidityRh=get(Humidity); h.pressureHpa=get(Pressure);
        h.lidarDistanceM=get(Distance); h.inSituWaterConcentration=get(InSitu); h.columnWaterConcentration=get(Column);
        for(size_t i=0;i<tec.size();++i) if(auto value=tec[i].nearest(time)) h.tec[i]=*value;
        return h;
    }
};
