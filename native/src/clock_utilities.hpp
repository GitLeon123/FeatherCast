#pragma once

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace feathercast::clock_utilities {

struct ClockSnapshot {
  std::chrono::year_month_day localDate{};
  int localHour = 0;
  int localMinute = 0;
  int localSecond = 0;
  long long epochSeconds = 0;
};

struct Result {
  std::wstring stableId;
  std::wstring title;
  std::wstring value;
  std::vector<std::wstring> keywords;
};

inline std::wstring Normalize(std::wstring value) {
  const auto first = std::find_if_not(value.begin(), value.end(), [](wchar_t ch) {
    return std::iswspace(ch) != 0;
  });
  const auto last = std::find_if_not(value.rbegin(), value.rend(), [](wchar_t ch) {
    return std::iswspace(ch) != 0;
  }).base();
  if (first >= last) return L"";
  value = std::wstring(first, last);
  for (auto& ch : value) ch = static_cast<wchar_t>(std::towlower(ch));
  return value;
}

inline std::wstring TwoDigits(int value) {
  if (value >= 0 && value < 100) {
    return {static_cast<wchar_t>(L'0' + value / 10),
            static_cast<wchar_t>(L'0' + value % 10)};
  }
  if (value < 0 && value > -10) {
    return {L'-', static_cast<wchar_t>(L'0' - value)};
  }
  return std::to_wstring(value);
}

inline std::wstring FourDigits(int value) {
  if (value >= 0 && value < 10000) {
    return {static_cast<wchar_t>(L'0' + (value / 1000) % 10),
            static_cast<wchar_t>(L'0' + (value / 100) % 10),
            static_cast<wchar_t>(L'0' + (value / 10) % 10),
            static_cast<wchar_t>(L'0' + value % 10)};
  }
  return std::to_wstring(value);
}

inline std::pair<int, unsigned> IsoWeek(std::chrono::year_month_day date) {
  using namespace std::chrono;
  const sys_days day{date};
  const unsigned isoWeekday = weekday{day}.iso_encoding();
  const sys_days thursday = day + days{4 - static_cast<int>(isoWeekday)};
  const year isoYear = year_month_day{thursday}.year();
  const sys_days januaryFourth = sys_days{isoYear / January / 4};
  const unsigned januaryFourthWeekday = weekday{januaryFourth}.iso_encoding();
  const sys_days weekOneMonday =
      januaryFourth - days{static_cast<int>(januaryFourthWeekday) - 1};
  const auto week = static_cast<unsigned>(
      (day - weekOneMonday).count() / 7 + 1);
  return {static_cast<int>(isoYear), week};
}

inline std::optional<Result> Evaluate(std::wstring_view query,
                                      const ClockSnapshot& clock) {
  while (!query.empty() && std::iswspace(query.front()) != 0) query.remove_prefix(1);
  while (!query.empty() && std::iswspace(query.back()) != 0) query.remove_suffix(1);
  if (query.size() < 4 || query.size() > 14) return std::nullopt;

  wchar_t buffer[16];
  for (std::size_t i = 0; i < query.size(); ++i) {
    buffer[i] = static_cast<wchar_t>(std::towlower(query[i]));
  }
  const std::wstring_view normalized(buffer, query.size());
  const int year = static_cast<int>(clock.localDate.year());
  const unsigned month = static_cast<unsigned>(clock.localDate.month());
  const unsigned day = static_cast<unsigned>(clock.localDate.day());

  if (normalized == L"time" || normalized == L"local time") {
    return Result{L"local-time", L"Local Time",
                  TwoDigits(clock.localHour) + L":" +
                      TwoDigits(clock.localMinute) + L":" +
                      TwoDigits(clock.localSecond),
                  {L"time", L"local time", L"clock"}};
  }
  if (normalized == L"date" || normalized == L"today") {
    return Result{L"local-date", L"Local Date",
                  FourDigits(year) + L"-" +
                      TwoDigits(static_cast<int>(month)) + L"-" +
                      TwoDigits(static_cast<int>(day)),
                  {L"date", L"today", L"calendar"}};
  }
  if (normalized == L"week number" || normalized == L"iso week") {
    const auto [isoYear, week] = IsoWeek(clock.localDate);
    return Result{L"iso-week", L"ISO Week",
                  FourDigits(isoYear) + L"-W" +
                      TwoDigits(static_cast<int>(week)),
                  {L"week", L"week number", L"iso week"}};
  }
  if (normalized == L"unix time" || normalized == L"unix timestamp") {
    return Result{L"unix-time", L"Unix Time",
                  std::to_wstring(clock.epochSeconds),
                  {L"unix", L"timestamp", L"epoch"}};
  }
  return std::nullopt;
}

}  // namespace feathercast::clock_utilities
