#pragma once
// Outpost sun/moon almanac — pure computation, no radio needed.
// Solar math: standard NOAA sunrise/sunset algorithm. Lunar phase: simple
// synodic algorithm. All times UTC, minutes after midnight.

#include <math.h>
#include <stdint.h>

namespace OutpostAlmanac {

static constexpr double DEG = 57.29577951308232;
static constexpr double RAD = 0.017453292519943295;

// Civil date from Unix epoch (Howard Hinnant's algorithm).
inline void ymdFromEpoch(uint32_t epoch, int &y, int &m, int &d)
{
    int64_t z = (int64_t)(epoch / 86400) + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);              // [0, 146096]
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; // [0, 399]
    y = (int)(yoe + era * 400);
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);   // [0, 365]
    uint64_t mp = (5 * doy + 2) / 153;                        // [0, 11]
    d = (int)(doy - (153 * mp + 2) / 5 + 1);                  // [1, 31]
    m = (int)(mp + (mp < 10 ? 3 : -9));                       // [1, 12]
    y += (m <= 2);
}

struct SunTimes {
    bool valid = false;   // false when polar day/night (no rise/set)
    int riseMin = 0;      // UTC minutes after midnight
    int setMin = 0;
};

// NOAA sunrise/sunset. zenithDeg=90.833 for rise/set.
inline SunTimes sunRiseSet(double lat, double lon, int y, int m, int d, double zenithDeg = 90.833)
{
    SunTimes st;
    // Day of year
    static const int cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    int n = cum[m - 1] + d + (((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) && m > 2 ? 1 : 0);
    double lngHour = lon / 15.0;
    for (int pass = 0; pass < 2; pass++) {
        bool isRise = (pass == 0);
        double t = n + ((isRise ? 6.0 : 18.0) - lngHour) / 24.0;
        double M = (0.9856 * t) - 3.289;
        double L = fmod(M + (1.916 * sin(M * RAD)) + (0.020 * sin(2 * M * RAD)) + 282.634, 360.0);
        if (L < 0) L += 360.0;
        double RA = fmod(atan2(0.91764 * tan(L * RAD), 1.0) * DEG, 360.0);
        if (RA < 0) RA += 360.0;
        double Lq = floor(L / 90.0) * 90.0, RAq = floor(RA / 90.0) * 90.0;
        RA += (Lq - RAq);
        RA /= 15.0;
        double sinDec = 0.39782 * sin(L * RAD);
        double cosDec = cos(asin(sinDec));
        double cosH = (cos(zenithDeg * RAD) - (sinDec * sin(lat * RAD))) / (cosDec * cos(lat * RAD));
        if (cosH > 1.0 || cosH < -1.0)
            return st; // sun never rises/sets today at this latitude
        double H = isRise ? 360.0 - acos(cosH) * DEG : acos(cosH) * DEG;
        H /= 15.0;
        double T = H + RA - (0.06571 * t) - 6.622;
        double UT = fmod(T - lngHour, 24.0);
        if (UT < 0) UT += 24.0;
        int mins = (int)(UT * 60.0 + 0.5);
        if (isRise) st.riseMin = mins; else st.setMin = mins;
    }
    st.valid = true;
    return st;
}

// Solar elevation in degrees at a given UTC minute (for astro-dark search).
inline double sunElevation(double lat, double lon, int y, int m, int d, int utcMin)
{
    static const int cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    int n = cum[m - 1] + d + (((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) && m > 2 ? 1 : 0);
    double t = n + ((utcMin / 60.0) - lon / 15.0) / 24.0;
    double M = (0.9856 * t) - 3.289;
    double L = fmod(M + (1.916 * sin(M * RAD)) + (0.020 * sin(2 * M * RAD)) + 282.634, 360.0);
    if (L < 0) L += 360.0;
    double sinDec = 0.39782 * sin(L * RAD);
    double dec = asin(sinDec);
    // Hour angle
    double lst = fmod(M * 0 + 280.46061837 + 360.98564736629 * (t - 0.5) + lon, 360.0);
    if (lst < 0) lst += 360.0;
    double ra = fmod(atan2(0.91764 * tan(L * RAD), 1.0) * DEG, 360.0);
    if (ra < 0) ra += 360.0;
    double H = (lst - ra) * RAD;
    if (H > M_PI) H -= 2 * M_PI;
    if (H < -M_PI) H += 2 * M_PI;
    double elev = asin(sinDec * sin(lat * RAD) + cos(dec) * cos(lat * RAD) * cos(H));
    return elev * DEG;
}

struct NightInfo {
    bool valid = false;
    int darkStartMin = 0; // first minute after sunset with sun < -18 deg (UTC)
    int darkEndMin = 0;   // last minute before sunrise with sun < -18 deg (UTC)
    bool allNight = false; // dark the whole 24h (polar night)
};

// Find astronomical-dark window by scanning minutes. Cheap: 1440 iterations.
inline NightInfo astroDark(double lat, double lon, int y, int m, int d)
{
    NightInfo ni;
    int start = -1, end = -1;
    for (int min = 0; min < 1440; min += 2) {
        if (sunElevation(lat, lon, y, m, d, min) < -18.0) {
            if (start < 0) start = min;
            end = min;
        }
    }
    if (start < 0)
        return ni; // never gets astronomically dark
    ni.valid = true;
    ni.darkStartMin = start;
    ni.darkEndMin = end;
    ni.allNight = (start == 0 && end >= 1438);
    return ni;
}

// Moon phase 0.0..1.0 (0=new, 0.5=full). Simple synodic algorithm.
inline double moonPhase(uint32_t epoch)
{
    // Known new moon: 2000-01-06 18:14 UTC = 947182440
    double days = ((double)epoch - 947182440.0) / 86400.0;
    double phase = fmod(days / 29.53058867, 1.0);
    if (phase < 0) phase += 1.0;
    return phase;
}

inline const char *moonName(double phase)
{
    if (phase < 0.0339 || phase > 0.9661) return "New Moon";
    if (phase < 0.2161) return "Waxing Crescent";
    if (phase < 0.2839) return "First Quarter";
    if (phase < 0.4661) return "Waxing Gibbous";
    if (phase < 0.5339) return "Full Moon";
    if (phase < 0.7161) return "Waning Gibbous";
    if (phase < 0.7839) return "Last Quarter";
    return "Waning Crescent";
}

inline void fmtTime(char *dst, size_t n, int mins)
{
    mins = ((mins % 1440) + 1440) % 1440;
    snprintf(dst, n, "%02d:%02d", mins / 60, mins % 60);
}

} // namespace OutpostAlmanac
